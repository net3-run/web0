#include "web0/plugin/plugin_context.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/client/plugin_platform.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/host_channel.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_op.h"
#include "web0/plugin/window_options.h"

namespace web0 {

namespace {

// Gives the exception a catch of a builtin call holds back to the page when
// the call is over: alone, the catch would drop it. It is made after the
// catch and goes first, and that order is what gives the exception back.
struct RethrowOnExit {
  explicit RethrowOnExit(v8::TryCatch& one) : try_catch(one) {}
  RethrowOnExit(const RethrowOnExit&) = delete;
  RethrowOnExit& operator=(const RethrowOnExit&) = delete;

  ~RethrowOnExit() {
    if (try_catch.HasCaught()) {
      try_catch.ReThrow();
    }
  }

  v8::TryCatch& try_catch;
};
}  // namespace

// static
void PluginContext::BuiltinCall(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  // A getter of an argument may throw. This catch is the innermost one of the
  // call, so `HasPendingException` speaks of this call alone and not of an
  // exception a catch around it holds; what this one holds goes back to the
  // page.
  v8::TryCatch try_catch(isolate);
  RethrowOnExit rethrow{try_catch};
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    ThrowError(isolate, "the plugin context is gone");
    return;
  }
  auto* entry = static_cast<const BuiltinExport*>(
      info.Data().As<v8::External>()->Value(
          v8::kExternalPointerTypeTagDefault));
  if (!entry) {
    return;
  }
  const std::string_view name = entry->name;
  const bool host = self->record_->kind == CallerKind::kHost;
  WindowOp op;
  BuiltinResult result = BuiltinResult::kVoid;
  if (name == "open") {
    // The startup script opens with every capability; a page opens with the
    // ones of an application page, cropped by the grant of its window (1602,
    // 1603).
    WindowOp seed;
    seed.cap = Platform().AppPageCap();
    seed.caller_cap = self->BuiltinGrant();
    seed.caller_is_host = host;
    std::string error;
    v8::Local<v8::Value> options =
        info.Length() > 0 ? info[0] : v8::Undefined(isolate).As<v8::Value>();
    if (!ReadWindowOp(self, options, &seed, &op, &error)) {
      self->Refuse(error);
      return;
    }
    // The startup script opens a page by its url; the answer of a
    // `new_window` ask is the one place that may leave it out (1303).
    if (host && !op.url_have) {
      self->Refuse("open wants a url of the page");
      return;
    }
    op.kind = WindowOpKind::kCreate;
    result = BuiltinResult::kHandle;
  } else if (name == "self") {
    // The window of the frame the context speaks for, from the grant the UI
    // thread published. The handle is synchronous: no call of the UI thread
    // is behind it (1303).
    const std::optional<int64_t> window_id =
        GrantWindowOfToken(self->record_->token_hi, self->record_->token_lo);
    if (!window_id) {
      self->ThrowNamed("NoWindow", "the page has no window");
      return;
    }
    info.GetReturnValue().Set(BuiltinWindowHandle(isolate, context, *window_id,
                                                 /*generation=*/1));
    return;
  } else if (name == "bounds") {
    op.kind = WindowOpKind::kBoundsGet;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
    result = BuiltinResult::kBounds;
  } else if (name == "close") {
    op.kind = WindowOpKind::kClose;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "show") {
    op.kind = WindowOpKind::kShow;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "hide") {
    op.kind = WindowOpKind::kHide;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "drag") {
    op.kind = WindowOpKind::kDrag;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "minimize") {
    op.kind = WindowOpKind::kMinimize;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "maximize") {
    op.kind = WindowOpKind::kMaximize;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "restore") {
    op.kind = WindowOpKind::kRestore;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "focus") {
    op.kind = WindowOpKind::kFocus;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "title") {
    // `title(win)` reads, and `title(win, text)` writes (1303). The read is
    // `win:read`, the write `win:write`, as the table of the module names
    // them; the UI thread checks both again.
    op.window_id = BuiltinWindowIdArg(context, info, 0);
    if (info.Length() > 1 && !info[1]->IsUndefined() && !info[1]->IsNull()) {
      if (!info[1]->IsString()) {
        self->Refuse("title takes a string");
        return;
      }
      v8::String::Utf8Value text(isolate, info[1]);
      if (!*text) {
        return;
      }
      op.kind = WindowOpKind::kTitleSet;
      op.title.assign(*text, text.length());
    } else {
      op.kind = WindowOpKind::kTitleGet;
      result = BuiltinResult::kTitle;
    }
  } else if (name == "set") {
    // One round trip over the bounds, the title and the shape switches
    // (1303). The bounds are the edges the ask writes: a side left out keeps
    // what the window has. A switch of the shape asks for `win:shape` next to
    // the `win:write` of the call, and a caller that lacks either loses the
    // whole call.
    if (info.Length() < 2 || !info[1]->IsObject()) {
      self->Refuse("set takes the window and an object of changes");
      return;
    }
    v8::Local<v8::Object> changes = info[1].As<v8::Object>();
    const auto edge = [&](uint32_t bit, const char* key, int32_t* out) {
      v8::Local<v8::Value> value;
      if (!changes->Get(context, StringOf(isolate, key)).ToLocal(&value)) {
        // The getter threw: the page sees its exception, and the call stops.
        return false;
      }
      if (value->IsUndefined() || value->IsNull()) {
        return true;
      }
      if (!NumberField(value, out)) {
        return false;
      }
      op.bounds_have |= bit;
      return true;
    };
    if (!edge(kEdgeX, "x", &op.bounds.x) ||
        !edge(kEdgeY, "y", &op.bounds.y) ||
        !edge(kEdgeWidth, "width", &op.bounds.width) ||
        !edge(kEdgeHeight, "height", &op.bounds.height)) {
      self->Refuse("the bounds of set are numbers");
      return;
    }
    v8::Local<v8::Value> title;
    if (!changes->Get(context, StringOf(isolate, "title")).ToLocal(&title)) {
      // The getter threw, and the call stops with it.
      return;
    }
    if (!title->IsUndefined() && !title->IsNull()) {
      if (!title->IsString()) {
        self->Refuse("the title of set is a string");
        return;
      }
      v8::String::Utf8Value text(isolate, title);
      if (!*text) {
        return;
      }
      op.title.assign(*text, text.length());
      op.title_have = true;
    }
    if (!BuiltinShapeOf(isolate, context, changes, &op.shape,
                        &op.shape_have)) {
      self->Refuse("the switches of set are booleans");
      return;
    }
    const std::optional<CapSet>& shape_cap = CapOf(WindowAction::kShape);
    if (op.shape_have != 0 &&
        (!shape_cap || !HasCap(self->BuiltinGrant(), *shape_cap))) {
      self->ThrowNamed("NotAllowed",
                       "set with a switch of the shape wants win:shape");
      return;
    }
    op.kind = WindowOpKind::kSet;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "move") {
    int32_t x = 0;
    int32_t y = 0;
    if (!BuiltinIntArg(context, info, 1, &x) ||
        !BuiltinIntArg(context, info, 2, &y)) {
      self->Refuse("move takes the window, x and y");
      return;
    }
    op.kind = WindowOpKind::kMove;
    op.bounds.x = x;
    op.bounds.y = y;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "boundsSet") {
    if (info.Length() < 2 || !info[1]->IsObject()) {
      self->Refuse("boundsSet takes the window and a rectangle");
      return;
    }
    v8::Local<v8::Object> rect = info[1].As<v8::Object>();
    const auto number = [&](const char* key, int32_t* out) {
      v8::Local<v8::Value> value;
      if (!rect->Get(context, StringOf(isolate, key)).ToLocal(&value)) {
        // The getter threw, and the call stops with it.
        return false;
      }
      if (value->IsUndefined() || value->IsNull()) {
        return false;
      }
      return NumberField(value, out);
    };
    if (!number("x", &op.bounds.x) || !number("y", &op.bounds.y) ||
        !number("width", &op.bounds.width) ||
        !number("height", &op.bounds.height)) {
      self->Refuse("boundsSet wants x, y, width and height");
      return;
    }
    op.bounds_have = kEdgeAll;
    op.kind = WindowOpKind::kBoundsSet;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "shapeSet") {
    if (info.Length() < 2 ||
        !BuiltinShapeOf(isolate, context, info[1], &op.shape, &op.shape_have)) {
      self->Refuse("shapeSet takes the window and an object of switches");
      return;
    }
    op.kind = WindowOpKind::kShapeSet;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "on") {
    uint32_t mask = 0;
    if (info.Length() < 3 || !info[2]->IsFunction() ||
        !BuiltinEventMaskOf(isolate, context, info[1], &mask)) {
      self->Refuse("on takes the window, the kinds of events and a function");
      return;
    }
    const int64_t window_id = BuiltinWindowIdArg(context, info, 0);
    // A getter of an argument threw: the page sees its exception, and nothing
    // is subscribed.
    if (isolate->HasPendingException()) {
      return;
    }
    if (window_id == 0) {
      self->Refuse("on takes the handle of the window it watches");
      return;
    }
    auto* event = new BuiltinEvent();
    event->self = self;
    event->alive = self->record_->sink.alive;
    event->fn.Reset(isolate, info[2].As<v8::Function>());
    HostEventCallback callback;
    callback.data = event;
    callback.call = &PluginContext::BuiltinEventCall;
    callback.drop = &PluginContext::DropBuiltinEvent;
    uint64_t subscription = 0;
    const web0_pl_status_t status = HostService::Get().Subscribe(
        self->record_->id, window_id, mask, callback, &subscription);
    if (status != WEB0_PL_OK) {
      event->self = nullptr;
      event->fn.Reset();
      delete event;
      ThrowError(isolate, StatusMessage(status, {}));
      return;
    }
    self->builtin_event_li_.insert(event);
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(IdNumber(subscription))));
    return;
  } else if (name == "off") {
    // One `off` answers both kinds of subscription (1707): the word of a
    // script carries the counter alone, and the kind of the table it names is
    // the one this call gives it. A word of the events and one of the messages
    // never meet, as one table never holds both.
    uint64_t number = 0;
    if (info.Length() < 1 || !SafeSubscriptionId(isolate, info[0], &number)) {
      return;
    }
    const uint64_t message = IdOf(IdKind::kMessage, number);
    for (BuiltinMsg* sub : self->msg_sub_li_) {
      if (sub->id == message) {
        self->ForgetBuiltinMsg(sub);
        delete sub;
        return;
      }
    }
    HostService::Get().Unsubscribe(self->record_->id,
                                   IdOf(IdKind::kSubscription, number));
    return;
  } else if (name == "onMsg") {
    // The subscription to the messages of the startup script (1303). It
    // lives here, outside the host service: the messages of a page arrive on
    // the thread of the page, through `__web0Msg`, and there is nothing for
    // the UI thread to check — the page can only hear for itself.
    std::vector<std::string> channel_li;
    if (info.Length() < 2 || !info[1]->IsFunction() ||
        !ChannelNamesOf(isolate, context, info[0], &channel_li)) {
      self->Refuse("onMsg takes the names of the channels and a function");
      return;
    }
    auto* sub = new BuiltinMsg();
    sub->self = self;
    sub->alive = self->record_->sink.alive;
    sub->id = AllocId(IdKind::kMessage);
    sub->channel_li = std::move(channel_li);
    sub->fn.Reset(isolate, info[1].As<v8::Function>());
    self->msg_sub_li_.insert(sub);
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(IdNumber(sub->id))));
    return;
  } else if (name == "send") {
    // `send(win, channel, data)` of the startup script: one message to the
    // page of a window, over the service the pages post through (1303). The
    // value goes as the structured clone of V8, and a message that named no
    // value carries no bytes, which the page reads as undefined.
    if (info.Length() < 2 || !info[1]->IsString()) {
      self->Refuse("send takes the window and the name of a channel");
      return;
    }
    v8::String::Utf8Value channel(isolate, info[1]);
    if (!*channel) {
      self->Refuse("send takes a shorter channel");
      return;
    }
    const std::string channel_text(*channel,
                                   static_cast<size_t>(channel.length()));
    std::string error;
    if (!CheckHostMessage(channel_text, 0, &error)) {
      self->ThrowNamed("RangeError", error);
      return;
    }
    const int64_t window_id = BuiltinWindowIdArg(context, info, 0);
    // A getter of an argument threw: the script sees its own exception, and
    // nothing is sent.
    if (isolate->HasPendingException()) {
      return;
    }
    if (window_id == 0) {
      self->ThrowNamed("NoWindow", "send takes the handle of a window");
      return;
    }
    std::vector<uint8_t> bytes;
    if (info.Length() > 2 && !info[2]->IsUndefined() && !info[2]->IsNull()) {
      if (!SerializeMsgValue(isolate, context, info[2], &bytes)) {
        // The refusal of the clone left its TypeError: the script reads it.
        return;
      }
    }
    if (!CheckHostMessage(channel_text, bytes.size(), &error)) {
      self->ThrowNamed("RangeError", error);
      return;
    }
    // A window that is gone drops the message on the UI thread: a send is
    // fire and forget, as the `postHost` of a page is (1303). A message the
    // service does not take is the one failure the script hears.
    if (!HostService::Get().SendToPage(self->record_->id, window_id,
                                       std::move(channel_text),
                                       std::move(bytes))) {
      self->ThrowNamed("StateError",
                       "the message to the page was not taken");
      return;
    }
    return;
  } else if (name == "onHostMsg") {
    // `onHostMsg(channels, cb)` of the startup script: it hears the pages
    // that post, and the callback gets the handle of the window that sent and
    // the value (1303). The id comes from the space of the subscription ids
    // of the service, so one `off` answers this and a window subscription
    // alike.
    std::vector<std::string> channel_li;
    if (info.Length() < 2 || !info[1]->IsFunction() ||
        !ChannelNamesOf(isolate, context, info[0], &channel_li)) {
      self->Refuse("onHostMsg takes the names of the channels and a function");
      return;
    }
    auto* sub = new BuiltinMsg();
    sub->self = self;
    sub->alive = self->record_->sink.alive;
    sub->id = AllocId(IdKind::kMessage);
    sub->channel_li = std::move(channel_li);
    sub->fn.Reset(isolate, info[1].As<v8::Function>());
    self->msg_sub_li_.insert(sub);
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(IdNumber(sub->id))));
    return;
  } else if (name == "postHost") {
    // One message to the startup script (1303). The value goes as the
    // structured clone of V8: nothing transferable, and a value the clone
    // refuses is a TypeError. The identity of the window the caller speaks
    // for is a fact of the UI thread: the service resolves it, the call
    // names no window.
    if (info.Length() < 1 || !info[0]->IsString()) {
      self->Refuse("postHost takes the name of a channel");
      return;
    }
    v8::String::Utf8Value channel(isolate, info[0]);
    if (!*channel) {
      self->Refuse("postHost takes a shorter channel");
      return;
    }
    const std::string channel_text(*channel,
                                   static_cast<size_t>(channel.length()));
    std::string error;
    if (!CheckHostMessage(channel_text, 0, &error)) {
      self->ThrowNamed("RangeError", error);
      return;
    }
    std::vector<uint8_t> bytes;
    if (info.Length() > 1 && !info[1]->IsUndefined() && !info[1]->IsNull()) {
      if (!SerializeMsgValue(isolate, context, info[1], &bytes)) {
        // The refusal of the clone left its TypeError: the page reads it.
        return;
      }
    }
    if (!CheckHostMessage(channel_text, bytes.size(), &error)) {
      self->ThrowNamed("RangeError", error);
      return;
    }
    HostService::Get().PostHostMessage(self->record_->id,
                                       std::move(channel_text),
                                       std::move(bytes));
    return;
  } else {
    self->Throw("NotAllowed: the module has no " + std::string(name));
    return;
  }
  // A getter of an argument threw on the way here: the page sees its
  // exception, and nothing is asked of the UI thread.
  if (isolate->HasPendingException()) {
    return;
  }
  // Every window call names the window it acts on: no call falls back to the
  // window of the caller, `self()` writes it down (1303).
  if (op.kind != WindowOpKind::kCreate && op.window_id == 0) {
    self->Refuse("the call takes the handle of a window");
    return;
  }
  self->StartBuiltinCall(std::move(op), result, info);
}

}  // namespace web0
