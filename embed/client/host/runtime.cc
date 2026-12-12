#include "web0/client/host/runtime.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/notreached.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "gin/public/v8_platform.h"
#include "url/origin.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-message.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/host/module_loader.h"
#include "web0/client/site.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/v8_util.h"

namespace web0::host {

namespace {

// The words the call sites of the runtime share.
constexpr char kScriptGone[] = "the startup script is gone";
constexpr char kNoSuchExport[] = "the module of the client has no such export";

// The text of a V8 value, empty where it is not a string.
std::string TextOf(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value text(isolate, value);
  return std::string(web0::TextOf(*text, text.length()));
}

// The text of the arguments of console.log, as one line.
std::string TextOf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::string text;
  for (int i = 0; i < info.Length(); ++i) {
    if (i != 0) {
      text += ' ';
    }
    text += TextOf(isolate, info[i]);
  }
  return text;
}

// The data of the answer and the prevent of an ask: the id rides as the
// offset above kAppIdBase, for the external pointer of V8 holds a canonical
// address and an id of 2^52 is no address.
void* AskData(uint64_t request) {
  return reinterpret_cast<void*>(static_cast<uintptr_t>(request - kAppIdBase));
}

uint64_t AskOf(v8::Local<v8::Data> data) {
  return reinterpret_cast<uintptr_t>(
             data.As<v8::External>()->Value(
                 v8::kExternalPointerTypeTagDefault)) +
         kAppIdBase;
}

// Throws an Error of `text` under the name `name`, the shape a page reads of
// a StateError and a NoWindow.
void ThrowNamed(v8::Isolate* isolate,
                v8::Local<v8::Context> context,
                std::string_view name,
                std::string_view text) {
  v8::Local<v8::Value> error =
      v8::Exception::Error(StringOf(isolate, text));
  error.As<v8::Object>()
      ->Set(context, StringOf(isolate, "name"), StringOf(isolate, name))
      .Check();
  isolate->ThrowException(error);
}

// Throws the error of a call of `web0:app` that came after the first window:
// the name, the plugins and the rules of the app are before it.
void ThrowStateError(v8::Isolate* isolate, v8::Local<v8::Context> context) {
  ThrowNamed(isolate, context, "StateError", "the first window is there");
}

// The text of an error, with the file and the line where it was made.
std::string Describe(v8::Isolate* isolate,
                     v8::Local<v8::Context> context,
                     v8::Local<v8::Value> error) {
  std::string text = TextOf(isolate, error);
  v8::Local<v8::Message> message = v8::Exception::CreateMessage(isolate, error);
  if (message.IsEmpty()) {
    return text;
  }
  const int line = message->GetLineNumber(context).FromMaybe(0);
  const std::string from = TextOf(isolate, message->GetScriptResourceName());
  if (line > 0 && !from.empty() && from != "undefined") {
    text += " (" + from + ":" + std::to_string(line) + ")";
    return text;
  }
  // A runtime Error has no line of its own: its stack does.
  if (error->IsObject()) {
    v8::Local<v8::Value> stack;
    if (error.As<v8::Object>()
            ->Get(context, StringOf(isolate, "stack"))
            .ToLocal(&stack)) {
      const std::string trace = TextOf(isolate, stack);
      if (!trace.empty()) {
        text += "\n" + trace;
      }
    }
  }
  return text;
}

// The window calls of the startup script (1303). The runtime registers with
// the service as a caller of the host, and every window function of the
// module runs through the same slots and wakes the pages run through. The
// state lives here, next to the runtime, which the host thread owns alone.
struct HostWindowCall {
  v8::Global<v8::Promise::Resolver> resolver;
  enum class Kind { kBounds, kTitle, kVoid };
  Kind kind = Kind::kVoid;
};

struct HostWindow {
  uint64_t context = 0;
  v8::Isolate* isolate = nullptr;
  v8::Global<v8::Context> js_context;
  scoped_refptr<base::SequencedTaskRunner> runner;
  std::shared_ptr<std::atomic<bool>> alive;
  std::map<uint64_t, HostWindowCall> call_li;
  // One subscription of the startup script to the messages of the channels
  // it names (1303). The function lives on the isolate of the runtime, and
  // `off` or the stop of the runtime lets it go on that thread.
  struct MsgSub {
    std::vector<std::string> channel_li;
    v8::Global<v8::Function> fn;
  };
  std::map<uint64_t, MsgSub> msg_sub_li;
};

// One subscription of the startup script to the events of a window (1303).
// The service holds this by the pointer, and its drop is the only owner: the
// function of the script goes with it, on the thread of the runtime, where
// the isolate lives until the runtime itself does.
struct HostWindowEvent {
  v8::Global<v8::Function> fn;
};

// The table of the runtimes and the runtime of the script, defined below;
// the deliverers name them before their definitions.
std::map<Runtime*, std::shared_ptr<HostWindow>>& HostWindowLi();
Runtime* HostRuntimeOf();
void AfterTask(v8::Isolate* isolate);

// The marker of a subscription of the startup script, never an entry: the
// events go through DeliverHostWindowEvent, where the scopes of the runtime
// are up, as the events of a page go through the deliverer of its context
// (1303).
void HostWindowEventMarker(web0_pl_env_t /* env */,
                           void* /* data */,
                           const web0_pl_event_t* /* event */) {
  NOTREACHED() << "the events of the startup script go through its deliverer";
}

// One event of a window of the startup script, on the host thread: the same
// object the pages read, with the prevent of a close ask as the second
// argument (1303). What the callback throws is caught and logged, and no
// event takes the runtime down with it.
void DeliverHostWindowEvent(void* dispatch,
                            const HostEventCallback& cb,
                            const HostEvent& event) {
  auto* win = static_cast<HostWindow*>(dispatch);
  if (!win || !win->alive->load(std::memory_order_acquire) || !cb.call) {
    return;
  }
  auto* entry = static_cast<HostWindowEvent*>(cb.data);
  if (!entry || entry->fn.IsEmpty()) {
    return;
  }
  v8::Isolate::Scope isolate_scope(win->isolate);
  v8::HandleScope handle_scope(win->isolate);
  v8::Local<v8::Context> context = win->js_context.Get(win->isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(win->isolate);
  v8::Local<v8::Value> arg_li[2];
  const int argc = web0::BuiltinEventArgs(win->isolate, context, event, arg_li);
  entry->fn.Get(win->isolate)
      ->Call(context, v8::Undefined(win->isolate), argc, arg_li)
      .IsEmpty();
  if (try_catch.HasCaught()) {
    // What an event callback let escape is an uncaught error like any other
    // (1604): the `error` subscribers hear it, or the log has it.
    if (Runtime* self = HostRuntimeOf()) {
      self->ReportError(Runtime::ErrorPayloadOf(
          win->isolate, context, try_catch.Exception()));
    } else {
      LOG(WARNING) << "web0: the event callback of the startup script threw";
    }
    try_catch.Reset();
  }
  // The promises the callback queued settle here, as the promises of the
  // window calls do.
  AfterTask(win->isolate);
}

// The drop of a subscription of the startup script. The service calls it on
// the thread of the runtime, which owns the isolate the function lives on.
void DropHostWindowEvent(void* data) {
  auto* entry = static_cast<HostWindowEvent*>(data);
  delete entry;
}

// One message of a page to the startup script, on the host thread (1303):
// the callbacks of the channels hear the handle of the window that sent and
// the value the bytes carry. A message no callback takes, and one the clone
// cannot read back, is dropped with a note in the log.
void DeliverHostMessage(void* dispatch, const HostMessage& message) {
  auto* win = static_cast<HostWindow*>(dispatch);
  if (!win || !win->alive->load(std::memory_order_acquire)) {
    return;
  }
  v8::Isolate* isolate = win->isolate;
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = win->js_context.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Value> data;
  if (message.bytes.empty()) {
    // A message that named no value: the page sent no bytes, and the
    // callback reads undefined.
    data = v8::Undefined(isolate);
  } else if (!web0::DeserializeMsgValue(isolate, context, message.bytes,
                                        &data)) {
    LOG(WARNING) << "web0: a message of the host channel carries bytes it "
                    "cannot read";
    return;
  }
  v8::Local<v8::Value> arg_li[2] = {
      web0::BuiltinWindowHandle(isolate, context, message.window_id,
                                message.generation),
      data};
  // A callback may stop a subscription of its own: the walk is over a
  // snapshot, and one that went under an earlier callback is skipped. Every
  // callback has its own catch, so one that throws cannot take the others
  // down (1303).
  std::vector<uint64_t> walk_li;
  walk_li.reserve(win->msg_sub_li.size());
  for (const auto& [id, sub] : win->msg_sub_li) {
    walk_li.push_back(id);
  }
  for (const uint64_t id : walk_li) {
    const auto at = win->msg_sub_li.find(id);
    if (at == win->msg_sub_li.end() || at->second.fn.IsEmpty() ||
        std::find(at->second.channel_li.begin(), at->second.channel_li.end(),
                  message.channel) == at->second.channel_li.end()) {
      continue;
    }
    v8::TryCatch try_catch(isolate);
    at->second.fn.Get(isolate)
        ->Call(context, v8::Undefined(isolate), 2, arg_li)
        .IsEmpty();
    if (try_catch.HasCaught()) {
      // What a callback let escape is an uncaught error like any other
      // (1604): the `error` subscribers hear it, or the log has it.
      if (Runtime* self = HostRuntimeOf()) {
        self->ReportError(
            Runtime::ErrorPayloadOf(isolate, context, try_catch.Exception()));
      } else {
        LOG(WARNING) << "web0: the message callback of the startup script "
                        "threw";
      }
      try_catch.Reset();
    }
  }
  AfterTask(isolate);
}

// One subscription of the startup script to an app event (1604). The hub of
// the events holds it by the pointer, and its drop is the only owner, as the
// events of a window are.
struct HostAppEvent {
  v8::Global<v8::Function> fn;
};

// The marker of a subscription of the startup script to an app event: the
// deliveries go through Runtime::DeliverAppEvent, where the scopes of the
// runtime are up.
void HostAppEventMarker(void* /* data */, const AppEventPayload& /* payload */) {
  NOTREACHED() << "the app events of the startup script go through its deliverer";
}

void DropHostAppEvent(void* data) {
  auto* entry = static_cast<HostAppEvent*>(data);
  delete entry;
}

std::map<Runtime*, std::shared_ptr<HostWindow>>& HostWindowLi() {
  static base::NoDestructor<std::map<Runtime*, std::shared_ptr<HostWindow>>>
      li;
  return *li;
}

// The runtime of the startup script, where one is up: the process has one
// (1601). The callbacks that carry only a word of data find it here.
Runtime* HostRuntimeOf() {
  for (const auto& [runtime, win] : HostWindowLi()) {
    if (win->alive->load(std::memory_order_acquire)) {
      return runtime;
    }
  }
  return nullptr;
}

// The end of one task of the runtime: the microtasks it queued settle, and
// the rejections no handler took go out (1604). A terminated isolate runs
// neither.
void AfterTask(v8::Isolate* isolate) {
  if (!isolate->IsExecutionTerminating()) {
    isolate->PerformMicrotaskCheckpoint();
  }
  if (Runtime* self = HostRuntimeOf()) {
    self->FlushUnhandled();
  }
}

// The waker and the drainer of the calls of the startup script, defined
// below; the callbacks of the module name them before their definitions.
void WakeHostWindow(uint64_t context);
void DrainHostWindow(std::shared_ptr<HostWindow> win);

// The text of a rejection the host makes for a window call, as the pages
// read it (1603).
const char* WindowErrorName(web0_pl_status_t status) {
  switch (status) {
    case WEB0_PL_ERR_NOT_ALLOWED:
    case WEB0_PL_ERR_ARG:
    case WEB0_PL_ERR_BORROW:
      return "NotAllowed";
    case WEB0_PL_ERR_NO_WINDOW:
    case WEB0_PL_ERR_CLOSED:
      return "NoWindow";
    case WEB0_PL_ERR_UNSUPPORTED:
    case WEB0_PL_ERR_ABI:
      return "Unsupported";
    case WEB0_PL_ERR_STATE:
      return "StateError";
    default:
      return "Error";
  }
}

// The entry of one window function of the module: the name the export
// carries decides the operation, the argument the window. The process has
// one runtime (1601), whose caller of the service the calls run through.
void HostWindowOpCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  auto* entry = static_cast<const BuiltinExport*>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
  if (!entry) {
    return;
  }
  const std::string_view name = entry->name;
  if (HostWindowLi().empty()) {
    isolate->ThrowException(v8::Exception::Error(
        StringOf(isolate, kScriptGone)));
    return;
  }
  std::shared_ptr<HostWindow> win = HostWindowLi().begin()->second;
  if (!win->alive->load(std::memory_order_acquire)) {
    isolate->ThrowException(v8::Exception::Error(
        StringOf(isolate, kScriptGone)));
    return;
  }
  web0::WindowOp op;
  HostWindowCall call;
  if (name == "title") {
    // `title(win)` reads, and `title(win, text)` writes (1303).
    op.window_id = info.Length() > 0
                       ? web0::BuiltinWindowIdOf(context, info[0])
                       : 0;
    if (info.Length() > 1 && !info[1]->IsUndefined() && !info[1]->IsNull()) {
      if (!info[1]->IsString()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "title takes a string")));
        return;
      }
      op.kind = web0::WindowOpKind::kTitleSet;
      op.title = TextOf(isolate, info[1]);
    } else {
      op.kind = web0::WindowOpKind::kTitleGet;
      call.kind = HostWindowCall::Kind::kTitle;
    }
  } else if (name == "minimize") {
    op.kind = web0::WindowOpKind::kMinimize;
    op.window_id =
        info.Length() > 0 ? web0::BuiltinWindowIdOf(context, info[0]) : 0;
  } else if (name == "maximize") {
    op.kind = web0::WindowOpKind::kMaximize;
    op.window_id =
        info.Length() > 0 ? web0::BuiltinWindowIdOf(context, info[0]) : 0;
  } else if (name == "restore") {
    op.kind = web0::WindowOpKind::kRestore;
    op.window_id =
        info.Length() > 0 ? web0::BuiltinWindowIdOf(context, info[0]) : 0;
  } else if (name == "focus") {
    op.kind = web0::WindowOpKind::kFocus;
    op.window_id =
        info.Length() > 0 ? web0::BuiltinWindowIdOf(context, info[0]) : 0;
  } else if (name == "set") {
    // One round trip over the bounds, the title and the shape switches
    // (1303). The bounds are the edges the ask writes: a side left out keeps
    // what the window has. The startup script holds every capability, so the
    // shape switches are always in its range; the UI thread checks again.
    if (info.Length() < 2 || !info[1]->IsObject()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "set takes the window and an object of changes")));
      return;
    }
    v8::Local<v8::Object> changes = info[1].As<v8::Object>();
    const auto edge = [&](uint32_t bit, const char* key, int32_t* out) {
      v8::Local<v8::Value> value;
      if (!changes->Get(context, StringOf(isolate, key)).ToLocal(&value)) {
        // The getter threw: the script sees its exception, and the call
        // stops.
        return false;
      }
      if (value->IsUndefined() || value->IsNull()) {
        return true;
      }
      if (!web0::NumberField(value, out)) {
        return false;
      }
      op.bounds_have |= bit;
      return true;
    };
    if (!edge(web0::kEdgeX, "x", &op.bounds.x) ||
        !edge(web0::kEdgeY, "y", &op.bounds.y) ||
        !edge(web0::kEdgeWidth, "width", &op.bounds.width) ||
        !edge(web0::kEdgeHeight, "height", &op.bounds.height)) {
      if (!isolate->HasPendingException()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "the bounds of set are numbers")));
      }
      return;
    }
    v8::Local<v8::Value> title;
    if (!changes->Get(context, StringOf(isolate, "title")).ToLocal(&title)) {
      // The getter threw, and the call stops with it.
      return;
    }
    if (!title->IsUndefined() && !title->IsNull()) {
      if (!title->IsString()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "the title of set is a string")));
        return;
      }
      op.title = TextOf(isolate, title);
      op.title_have = true;
    }
    if (!web0::BuiltinShapeOf(isolate, context, changes, &op.shape,
                              &op.shape_have)) {
      if (!isolate->HasPendingException()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "the switches of set are booleans")));
      }
      return;
    }
    op.kind = web0::WindowOpKind::kSet;
    op.window_id = web0::BuiltinWindowIdOf(context, info[0]);
  } else if (name == "bounds") {
    op.kind = web0::WindowOpKind::kBoundsGet;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 0);
    call.kind = HostWindowCall::Kind::kBounds;
  } else if (name == "close") {
    op.kind = web0::WindowOpKind::kClose;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 0);
  } else if (name == "show") {
    op.kind = web0::WindowOpKind::kShow;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 0);
  } else if (name == "hide") {
    op.kind = web0::WindowOpKind::kHide;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 0);
  } else if (name == "drag") {
    op.kind = web0::WindowOpKind::kDrag;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 0);
  } else if (name == "move") {
    // `move(x, y, win)`, the window last, as the page writes it (1302).
    int32_t x = 0;
    int32_t y = 0;
    if (!web0::BuiltinIntArg(context, info, 0, &x) ||
        !web0::BuiltinIntArg(context, info, 1, &y)) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "move takes x and y")));
      return;
    }
    op.kind = web0::WindowOpKind::kMove;
    op.bounds.x = x;
    op.bounds.y = y;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 2);
  } else if (name == "boundsSet") {
    // `boundsSet(rect, win)`, the rectangle first, the window last (1302).
    if (info.Length() < 1 || !info[0]->IsObject()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "boundsSet takes a rectangle")));
      return;
    }
    v8::Local<v8::Object> rect = info[0].As<v8::Object>();
    const auto number = [&](const char* key, int32_t* out) {
      v8::Local<v8::Value> value;
      if (!rect->Get(context, StringOf(isolate, key)).ToLocal(&value)) {
        // The getter threw, and the call stops with it.
        return false;
      }
      if (value->IsUndefined() || value->IsNull()) {
        return false;
      }
      return web0::NumberField(value, out);
    };
    if (!number("x", &op.bounds.x) || !number("y", &op.bounds.y) ||
        !number("width", &op.bounds.width) ||
        !number("height", &op.bounds.height)) {
      if (!isolate->HasPendingException()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "boundsSet wants x, y, width and height")));
      }
      return;
    }
    op.bounds_have = web0::kEdgeAll;
    op.kind = web0::WindowOpKind::kBoundsSet;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 1);
  } else if (name == "shapeSet") {
    // `shapeSet(switches, win)`, the switches first, the window last (1302).
    // The startup script holds every capability, so the switches are always
    // in its range; the UI thread checks again.
    if (info.Length() < 1 ||
        !web0::BuiltinShapeOf(isolate, context, info[0], &op.shape,
                              &op.shape_have)) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "shapeSet takes an object of switches")));
      return;
    }
    op.kind = web0::WindowOpKind::kShapeSet;
    op.window_id = web0::BuiltinWindowIdArg(context, info, 1);
  } else if (name == "on") {
    // `on(kinds, cb, win)` of the startup script: the same subscription the
    // pages run, answered with the id of it at once (1302, 1303). The events
    // come back through DeliverHostWindowEvent, on this thread.
    uint32_t mask = 0;
    if (info.Length() < 2 || !info[1]->IsFunction() ||
        !web0::BuiltinEventMaskOf(isolate, context, info[0], &mask)) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "on takes the kinds of events and a function")));
      return;
    }
    const int64_t window_id = web0::BuiltinWindowIdArg(context, info, 2);
    // A getter of an argument threw: the script sees its exception, and
    // nothing is subscribed.
    if (isolate->HasPendingException()) {
      return;
    }
    // The startup script has no window of its own: an `on` that names none
    // watches a window id that never comes, so it is refused here (1303).
    if (window_id == 0) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "on takes the window it watches")));
      return;
    }
    auto* event = new HostWindowEvent();
    event->fn.Reset(isolate, info[1].As<v8::Function>());
    HostEventCallback callback;
    callback.data = event;
    callback.call = &HostWindowEventMarker;
    callback.drop = &DropHostWindowEvent;
    uint64_t subscription = 0;
    const web0_pl_status_t status = web0::HostService::Get().Subscribe(
        win->context, window_id, mask, callback, &subscription);
    if (status != WEB0_PL_OK) {
      event->fn.Reset();
      delete event;
      isolate->ThrowException(v8::Exception::Error(StringOf(
          isolate, WindowErrorName(status))));
      return;
    }
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(subscription)));
    return;
  } else if (name == "off") {
    // One `off` answers both kinds of subscription (1303): the ids of the
    // messages and the ids of the events draw from one space, so the id
    // names one of them and the other call is a no-op.
    uint64_t id = 0;
    if (info.Length() < 1 || !web0::SafeSubscriptionId(isolate, info[0], &id)) {
      return;
    }
    const auto at = win->msg_sub_li.find(id);
    if (at != win->msg_sub_li.end()) {
      at->second.fn.Reset();
      win->msg_sub_li.erase(at);
    } else {
      web0::HostService::Get().Unsubscribe(win->context, id);
    }
    info.GetReturnValue().Set(v8::Undefined(isolate));
    return;
  } else if (name == "send") {
    // `send(win, channel, data)`: one message to the page of a window, over
    // the service the pages post through (1303). The value goes as the
    // structured clone of V8, and a message that named no value carries no
    // bytes, which the page reads as undefined.
    if (info.Length() < 2 || !info[1]->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(StringOf(
          isolate, "send takes the window and the name of a channel")));
      return;
    }
    v8::String::Utf8Value channel(isolate, info[1]);
    if (!*channel) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "send takes a shorter channel")));
      return;
    }
    if (static_cast<size_t>(channel.length()) > web0::kHostMessageByteMax) {
      isolate->ThrowException(v8::Exception::RangeError(StringOf(
          isolate, "send takes a channel of at most " +
                       std::to_string(web0::kHostMessageByteMax) + " bytes")));
      return;
    }
    const int64_t window_id = web0::BuiltinWindowIdOf(context, info[0]);
    // A getter of an argument threw: the script sees its own exception, and
    // nothing is sent.
    if (isolate->HasPendingException()) {
      return;
    }
    if (window_id == 0) {
      ThrowNamed(isolate, context, "NoWindow",
                 "send wants the handle of a window");
      return;
    }
    std::vector<uint8_t> bytes;
    if (info.Length() > 2 && !info[2]->IsUndefined() && !info[2]->IsNull()) {
      if (!web0::SerializeMsgValue(isolate, context, info[2], &bytes)) {
        // The refusal of the clone left its TypeError: the script reads it.
        return;
      }
    }
    if (bytes.size() > web0::kHostMessageByteMax) {
      isolate->ThrowException(v8::Exception::RangeError(StringOf(
          isolate, "send takes a value of at most " +
                       std::to_string(web0::kHostMessageByteMax) + " bytes")));
      return;
    }
    // A window that is gone drops the message on the UI thread: a send is
    // fire and forget, as the `postHost` of a page is (1303). A message the
    // service does not take is the one failure the script hears.
    if (!web0::HostService::Get().SendToPage(
            win->context, window_id,
            std::string(*channel, channel.length()), std::move(bytes))) {
      ThrowNamed(isolate, context, "StateError",
                 "the message to the page was not taken");
      return;
    }
    info.GetReturnValue().Set(v8::Undefined(isolate));
    return;
  } else if (name == "onHostMsg") {
    // `onHostMsg(channels, cb)`: the startup script hears the pages that
    // post, and the callback gets the handle of the window that sent and the
    // value (1303). The id comes from the space of subscription ids of the
    // service, so one `off` answers this and a window subscription alike.
    std::vector<std::string> channel_li;
    if (info.Length() < 2 || !info[1]->IsFunction()) {
      isolate->ThrowException(v8::Exception::TypeError(StringOf(
          isolate, "onHostMsg takes the names of the channels and a function")));
      return;
    }
    if (!web0::ChannelNamesOf(isolate, context, info[0], &channel_li)) {
      // A getter of an element threw: the script sees its own exception.
      if (isolate->HasPendingException()) {
        return;
      }
      isolate->ThrowException(v8::Exception::TypeError(StringOf(
          isolate, "onHostMsg takes the names of the channels and a function")));
      return;
    }
    const uint64_t subscription = web0::HostService::AllocId();
    HostWindow::MsgSub& sub = win->msg_sub_li[subscription];
    sub.channel_li = std::move(channel_li);
    sub.fn.Reset(isolate, info[1].As<v8::Function>());
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(subscription)));
    return;
  } else {
    isolate->ThrowException(v8::Exception::Error(
        StringOf(isolate, "the module of the client has no such export")));
    return;
  }
  // A getter of an argument threw on the way here: the script sees its
  // exception, and nothing is asked of the UI thread.
  if (isolate->HasPendingException()) {
    return;
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  web0_pl_call_t call_desc = {};
  call_desc.abi_version = WEB0_PL_ABI_VERSION;
  call_desc.struct_size = sizeof(call_desc);
  call_desc.waker.ctx = win->context;
  call_desc.waker.wake = &WakeHostWindow;
  uint64_t token = 0;
  const web0_pl_status_t status =
      web0::HostService::Get().StartOp(win->context, std::move(op), &call_desc,
                                       &token);
  if (status != WEB0_PL_OK) {
    // The service refused the call at once: the promise hears it here.
    resolver->Reject(context, v8::Exception::Error(StringOf(
                                  isolate, WindowErrorName(status))))
        .Check();
    info.GetReturnValue().Set(promise);
    return;
  }
  // The call is on its way to the UI thread: the resolver of its promise
  // goes with the record, and the drain settles through it.
  call.resolver.Reset(isolate, resolver);
  win->call_li.emplace(token, std::move(call));
  info.GetReturnValue().Set(promise);
}

// The waker of a window call of the startup script: one drain of the calls
// the UI thread completed, on the host thread.
void WakeHostWindow(uint64_t context) {
  std::shared_ptr<HostWindow> win;
  for (const auto& [runtime, entry] : HostWindowLi()) {
    if (entry->context == context) {
      win = entry;
      break;
    }
  }
  if (!win || !win->alive->load(std::memory_order_acquire) || !win->runner) {
    return;
  }
  win->runner->PostTask(
      FROM_HERE,
      base::BindOnce(&DrainHostWindow, std::move(win)));
}

// Takes every window call the UI thread completed, on the host thread, and
// settles the promise of each with what the call answered.
void DrainHostWindow(std::shared_ptr<HostWindow> win) {
  if (!win->alive->load(std::memory_order_acquire) || win->call_li.empty()) {
    return;
  }
  v8::Isolate::Scope isolate_scope(win->isolate);
  v8::HandleScope handle_scope(win->isolate);
  v8::Local<v8::Context> context = win->js_context.Get(win->isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  // The settle of a promise may refuse where the isolate is on its way out:
  // the exception is caught here and logged, as a page event is.
  v8::TryCatch try_catch(win->isolate);
  for (auto it = win->call_li.begin(); it != win->call_li.end();) {
    HostResult result;
    const web0_pl_status_t status =
        HostService::Get().TakeCall(win->context, it->first, &result);
    if (status == WEB0_PL_PENDING) {
      ++it;
      continue;
    }
    HostWindowCall call = std::move(it->second);
    it = win->call_li.erase(it);
    v8::Local<v8::Promise::Resolver> resolver =
        call.resolver.Get(win->isolate);
    call.resolver.Reset();
    // A record without a resolver has no promise to settle: the call is
    // taken all the same, and nothing below dereferences it.
    if (resolver.IsEmpty()) {
      continue;
    }
    v8::Local<v8::Value> outcome;
    bool resolved = false;
    if (status == WEB0_PL_OK && result.status == WEB0_PL_OK) {
      switch (call.kind) {
        case HostWindowCall::Kind::kTitle:
          outcome =
              v8::String::NewFromUtf8(win->isolate, result.message.data(),
                                      v8::NewStringType::kNormal,
                                      result.message.size())
                  .ToLocalChecked();
          break;
        case HostWindowCall::Kind::kBounds: {
          // The rectangle of the window, as the object of its named sides:
          // the shape the pages read, and the one `boundsSet` and `set`
          // take, so what one call answers the next takes (1303).
          const HostRect& bounds = result.state.bounds;
          outcome = web0::BuiltinRectValue(
              win->isolate, context,
              web0_pl_rect_t{bounds.x, bounds.y, bounds.width,
                             bounds.height});
          break;
        }
        case HostWindowCall::Kind::kVoid:
          outcome = v8::Undefined(win->isolate);
          break;
      }
      resolved = true;
    } else {
      const web0_pl_status_t code =
          status == WEB0_PL_OK ? result.status : status;
      const std::string text =
          std::string(WindowErrorName(code)) + ": the call was refused" +
          (result.window_id != 0
               ? " (window " + std::to_string(result.window_id) + ")"
               : std::string());
      v8::Local<v8::Value> error =
          v8::Exception::Error(
              v8::String::NewFromUtf8(win->isolate, text.c_str(),
                                      v8::NewStringType::kNormal)
                  .ToLocalChecked());
      error.As<v8::Object>()
          ->Set(context,
                v8::String::NewFromUtf8(win->isolate, "name",
                                        v8::NewStringType::kNormal)
                    .ToLocalChecked(),
                v8::String::NewFromUtf8(
                    win->isolate, WindowErrorName(code),
                    v8::NewStringType::kNormal)
                    .ToLocalChecked())
          .Check();
      outcome = error;
    }
    if (resolved) {
      resolver->Resolve(context, outcome).IsJust();
    } else {
      resolver->Reject(context, outcome).IsJust();
    }
    if (try_catch.HasCaught()) {
      try_catch.Reset();
    }
  }
  AfterTask(win->isolate);
}

}  // namespace

Runtime::Runtime(Site* site,
                 const GURL& entry,
                 std::vector<std::string> arg_li,
                 DoneCallback on_done,
                 bool test,
                 HostServices services)
    : site_(site),
      entry_(entry),
      on_done_(std::move(on_done)),
      test_(test),
      arg_li_(std::move(arg_li)),
      services_(std::move(services)) {}

Runtime::~Runtime() {
  // On the host thread, after its message loop has ended (HostThread owns
  // this runtime and lets it go in CleanUp).
  holder_.reset();
}

void Runtime::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  // The plugins of the script make resources, and a wrapper of a resource is
  // an object of the cpp heap of its isolate (0304): the isolate of the script
  // carries one, as the isolate of a page does. The process initialized cppgc
  // with V8, before the renderer of the host came up.
  std::unique_ptr<v8::CppHeap> cpp_heap =
      v8::CppHeap::Create(gin::V8Platform::Get(), v8::CppHeapCreateParams({}));
  holder_ = std::make_unique<gin::IsolateHolder>(
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      gin::IsolateHolder::AccessMode::kSingleThread,
      gin::IsolateHolder::AllowAtomicsWaitMode::kDisallowAtomicsWait,
      gin::IsolateHolder::IsolateType::kUtility,
      gin::IsolateHolder::IsolateCreationMode::kNormal,
      /*create_histogram_callback=*/nullptr,
      /*add_histogram_sample_callback=*/nullptr,
      /*user_visible_task_runner=*/nullptr,
      /*best_effort_task_runner=*/nullptr, std::move(cpp_heap));
  isolate_ = holder_->isolate();
  isolate_atomic_.store(isolate_);
  v8::Isolate::Scope isolate_scope(isolate_);
  if (terminate_requested_.load()) {
    isolate_->TerminateExecution();
  }
  isolate_->SetMicrotasksPolicy(v8::MicrotasksPolicy::kAuto);
  isolate_->SetHostImportModuleDynamicallyCallback(&ModuleLoader::Import);
  isolate_->SetHostInitializeImportMetaObjectCallback(&Runtime::InitImportMeta);
  // The rejections that nobody hears are held here, and a task of the
  // runtime that ends reports the ones still unhandled as `error` events
  // (1604).
  isolate_->SetPromiseRejectCallback(&Runtime::OnPromiseReject);

  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = v8::Context::New(isolate_);
  if (context.IsEmpty()) {
    Done(false, "no context for the startup script");
    return;
  }
  context_.Reset(isolate_, context);
  loader_ = std::make_unique<ModuleLoader>(isolate_, context, site_, this);
  {
    v8::Context::Scope context_scope(context);
    Install(context);
  }
  // The startup script speaks for the application to the windows (1302):
  // one caller of the service, on the host thread, whose window calls wake
  // this loop.
  {
    auto win = std::make_shared<HostWindow>();
    win->isolate = isolate_;
    win->js_context.Reset(isolate_, context);
    win->runner = base::SingleThreadTaskRunner::GetCurrentDefault();
    win->alive = std::make_shared<std::atomic<bool>>(true);
    web0::HostContext info;
    info.kind = web0::CallerKind::kHost;
    info.runner = win->runner;
    // The events of the subscriptions of the script come back here, on this
    // thread, where the scopes of the runtime go up again (1303). The window
    // lives in the table of the runtimes until Stop, which unregisters the
    // caller before its state goes, so the pointer is good for every event.
    info.dispatch = win.get();
    info.deliver = &DeliverHostWindowEvent;
    // The messages of the pages come back here too, through the one receiver
    // of the host channel (1303): `onHostMsg` of the script hears them.
    info.msg_deliver = &DeliverHostMessage;
    win->context = web0::HostService::Get().RegisterContext(std::move(info));
    // The app events of 1604 go through the same host window state: one sink
    // on this thread, whose deliverer enters the isolate for every callback.
    // Set before the entry runs, so the script subscribes from the start.
    AppEventSink sink;
    sink.runner = win->runner;
    sink.alive = win->alive;
    sink.dispatch = win.get();
    sink.deliver = &Runtime::DeliverAppEvent;
    AppEvents::Get().SetSink(std::move(sink));
    HostWindowLi().emplace(this, std::move(win));
  }
  RunEntry();
  // A promise resolved from C++ (the entry of a script without a top-level
  // await) has its microtasks queued but no JavaScript call to unwind. Run
  // them once, outside the TryCatch of the entry, unless the script was
  // stopped.
  if (!isolate_->IsExecutionTerminating()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
  // The entry is done; a rejection it left unhandled goes out here (1604).
  FlushUnhandled();
}

void Runtime::Stop() {
  if (!started_) {
    return;
  }
  {
    v8::Isolate::Scope isolate_scope(isolate_);
    v8::HandleScope handle_scope(isolate_);
    if (isolate_->IsExecutionTerminating()) {
      isolate_->CancelTerminateExecution();
    }
    timeout_timer_li_.clear();
    interval_timer_li_.clear();
    timeout_li_.clear();
    interval_li_.clear();
    open_li_.clear();
    plugin_li_.clear();
    // The app events of the script end with the runtime: the hub drops every
    // subscription of it, on this thread, before the functions go (1604).
    reject_li_.clear();
    AppEvents::Get().ClearSink();
    // The caller of the windows goes with the runtime: the service cancels
    // the calls that wait, on this thread (1302, 1303).
    if (const auto win = HostWindowLi().extract(this); !win.empty()) {
      win.mapped()->alive->store(false, std::memory_order_release);
      if (win.mapped()->context != 0) {
        web0::HostService::Get().UnregisterContext(win.mapped()->context);
      }
      for (auto& [token, call] : win.mapped()->call_li) {
        call.resolver.Reset();
      }
      win.mapped()->call_li.clear();
      // The subscriptions to the messages of the channel go with the runtime,
      // on this thread, where their functions live (1303).
      for (auto& [id, sub] : win.mapped()->msg_sub_li) {
        sub.fn.Reset();
      }
      win.mapped()->msg_sub_li.clear();
      win.mapped()->js_context.Reset();
    }
    // The plugin side of the context goes before the modules: the plugins
    // hear the end of the context, and the service forgets its caller, on
    // this thread (1609).
    plugin_context_.reset();
    plugin_allow_li_.clear();
    plugin_wait_li_.clear();
    if (loader_) {
      loader_->Reset();
      loader_.reset();
    }
    context_.Reset();
  }
  // The isolate itself stays with holder_, which the destructor of this
  // Runtime lets go on the host thread after its loop ended. Stop only clears
  // the references and the pointers that name it: Terminate is forbidden once
  // this returned.
  isolate_atomic_.store(nullptr);
  isolate_ = nullptr;
  started_ = false;
}

void Runtime::Terminate() {
  terminate_requested_.store(true);
  v8::Isolate* isolate = isolate_atomic_.load();
  if (isolate) {
    isolate->TerminateExecution();
  }
}

v8::Local<v8::Function> Runtime::MakeFunction(
    v8::Local<v8::Context> context,
    v8::FunctionCallback callback) {
  return v8::Function::New(
             context, callback,
             v8::External::New(isolate_, this,
                               v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
}

void Runtime::Install(v8::Local<v8::Context> context) {
  v8::Local<v8::Object> global = context->Global();
  const auto set = [&](v8::Local<v8::Object> object, const char* name,
                       v8::FunctionCallback callback) {
    object->Set(context, StringOf(isolate_, name),
                MakeFunction(context, callback))
        .Check();
  };
  set(global, "setTimeout", &Runtime::SetTimeout);
  set(global, "setInterval", &Runtime::SetInterval);
  set(global, "clearTimeout", &Runtime::ClearTimeout);
  set(global, "clearInterval", &Runtime::ClearInterval);
  set(global, "queueMicrotask", &Runtime::QueueMicrotask);

  v8::Local<v8::Object> console = v8::Object::New(isolate_);
  set(console, "log", &Runtime::ConsoleInfo);
  set(console, "info", &Runtime::ConsoleInfo);
  set(console, "warn", &Runtime::ConsoleWarn);
  set(console, "error", &Runtime::ConsoleError);
  global->Set(context, StringOf(isolate_, "console"), console).Check();
}

void Runtime::RunEntry() {
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate_);

  v8::Local<v8::Module> module;
  if (!loader_->Load(entry_).ToLocal(&module)) {
    Done(false, Report(try_catch, context));
    return;
  }
  if (module->InstantiateModule(context, &ModuleLoader::Resolve).IsNothing()) {
    Done(false, Report(try_catch, context));
    return;
  }
  v8::Local<v8::Promise> promise;
  if (!loader_->Evaluate(module).ToLocal(&promise)) {
    Done(false, Report(try_catch, context));
    return;
  }
  v8::Local<v8::Function> on_ok =
      v8::Function::New(
          context,
          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            Self(info)->Done(true, std::string());
          },
          v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
          .ToLocalChecked();
  v8::Local<v8::Function> on_err =
      v8::Function::New(
          context,
          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            Runtime* self = Self(info);
            v8::Local<v8::Context> context =
                self->isolate_->GetCurrentContext();
            self->Done(false, Describe(self->isolate_, context, info[0]));
          },
          v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
          .ToLocalChecked();
  if (promise->Then(context, on_ok, on_err).IsEmpty()) {
    Done(false, "the entry could not be awaited");
  }
}

void Runtime::Done(bool ok, std::string error) {
  if (done_ || terminate_requested_.load()) {
    return;
  }
  done_ = true;
  if (!ok && !error.empty()) {
    Say(error, false, true);
  }
  if (on_done_) {
    std::move(on_done_).Run(ok, std::move(error));
  }
}

void Runtime::Say(const std::string& text, bool warning, bool error) {
  if (test_) {
    fprintf(stdout, "host: %s\n", text.c_str());
    fflush(stdout);
  } else if (error) {
    LOG(ERROR) << "host: " << text;
  } else if (warning) {
    LOG(WARNING) << "host: " << text;
  } else {
    LOG(INFO) << "host: " << text;
  }
}

std::string Runtime::Report(v8::TryCatch& try_catch,
                            v8::Local<v8::Context> context) {
  if (try_catch.HasTerminated()) {
    return "the startup script was stopped";
  }
  v8::Local<v8::Value> error = try_catch.Exception();
  if (error.IsEmpty()) {
    return "the startup script failed";
  }
  std::string text = Describe(isolate_, context, error);
  return text.empty() ? "the startup script failed" : text;
}

// static
void Runtime::DeliverAppEvent(void* dispatch,
                              const AppEventCallback& cb,
                              const AppEventPayload& payload) {
  auto* win = static_cast<HostWindow*>(dispatch);
  if (!win || !win->alive->load(std::memory_order_acquire) || !cb.data) {
    return;
  }
  auto* entry = static_cast<HostAppEvent*>(cb.data);
  if (entry->fn.IsEmpty()) {
    return;
  }
  v8::Isolate* isolate = win->isolate;
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = win->js_context.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate);
  // One event object per delivery, and where the script may answer, the
  // function of the answer carries the ask in its data, as the prevent of a
  // close ask carries it (1303, 1604).
  v8::Local<v8::Value> arg_li[2];
  int argc = 1;
  const auto text_value = [&](const std::string& text) {
    return v8::String::NewFromUtf8(isolate, text.data(),
                                   v8::NewStringType::kNormal,
                                   text.size()).ToLocalChecked();
  };
  switch (payload.kind) {
    case AppEventKind::kBeforeQuit: {
      // The exit waits while the callbacks run, and two seconds at the most:
      // the function marks the ask blocked, and the UI thread reads the
      // verdict (1604).
      arg_li[0] = v8::Object::New(isolate);
      v8::Local<v8::Function> prevent;
      if (v8::Function::New(
              context, &Runtime::AppPreventQuit,
              v8::External::New(isolate, AskData(payload.request),
                                v8::kExternalPointerTypeTagDefault))
              .ToLocal(&prevent)) {
        arg_li[1] = prevent;
        argc = 2;
      }
      break;
    }
    case AppEventKind::kWindowAllClosed:
      arg_li[0] = v8::Object::New(isolate);
      break;
    case AppEventKind::kNewWindow: {
      // What the page asked for, the opener in hand, and the answer: a set
      // of options of `open`, or null for a refusal. The page gets null from
      // its window.open either way; the window comes later, or never (1604).
      v8::Local<v8::Object> ask = v8::Object::New(isolate);
      ask->Set(context, StringOf(isolate, "url"), text_value(payload.text))
          .Check();
      ask->Set(context, StringOf(isolate, "name"), text_value(payload.name))
          .Check();
      v8::Local<v8::Object> features = v8::Object::New(isolate);
      features
          ->Set(context, StringOf(isolate, "has_width"),
                v8::Boolean::New(isolate, payload.has_width))
          .Check();
      features
          ->Set(context, StringOf(isolate, "has_height"),
                v8::Boolean::New(isolate, payload.has_height))
          .Check();
      features
          ->Set(context, StringOf(isolate, "width"),
                v8::Number::New(isolate, payload.width))
          .Check();
      features
          ->Set(context, StringOf(isolate, "height"),
                v8::Number::New(isolate, payload.height))
          .Check();
      ask->Set(context, StringOf(isolate, "features"), features).Check();
      ask
          ->Set(context, StringOf(isolate, "win"),
                web0::BuiltinWindowHandle(isolate, context, payload.window_id,
                                          payload.generation))
          .Check();
      ask
          ->Set(context, StringOf(isolate, "user_gesture"),
                v8::Boolean::New(isolate, payload.user_gesture))
          .Check();
      arg_li[0] = ask;
      v8::Local<v8::Function> answer;
      if (v8::Function::New(
              context, &Runtime::AppNewWindowAnswer,
              v8::External::New(isolate, AskData(payload.request),
                                v8::kExternalPointerTypeTagDefault))
              .ToLocal(&answer)) {
        arg_li[1] = answer;
        argc = 2;
      }
      break;
    }
    case AppEventKind::kUnresponsive: {
      // The window whose page stopped answering: with the handle in hand the
      // script may close it, or leave it be (1604).
      v8::Local<v8::Object> event = v8::Object::New(isolate);
      event
          ->Set(context, StringOf(isolate, "win"),
                web0::BuiltinWindowHandle(isolate, context, payload.window_id,
                                          payload.generation))
          .Check();
      event
          ->Set(context, StringOf(isolate, "id"),
                v8::Number::New(isolate,
                                static_cast<double>(payload.window_id)))
          .Check();
      event
          ->Set(context, StringOf(isolate, "generation"),
                v8::Number::New(isolate, payload.generation))
          .Check();
      arg_li[0] = event;
      break;
    }
    case AppEventKind::kError: {
      // An Error of the runtime's own, carrying the message and the stack of
      // the one the script let escape (1604).
      v8::Local<v8::Value> error = v8::Exception::Error(text_value(
          payload.text.empty() ? "an uncaught error" : payload.text));
      if (!payload.name.empty()) {
        error.As<v8::Object>()
            ->Set(context, StringOf(isolate, "stack"), text_value(payload.name))
            .Check();
      }
      arg_li[0] = error;
      break;
    }
  }
  entry->fn.Get(isolate)
      ->Call(context, v8::Undefined(isolate), argc, arg_li)
      .IsEmpty();
  if (try_catch.HasCaught()) {
    if (payload.kind == AppEventKind::kError) {
      // An error event that throws reports no second error: the log has it.
      LOG(WARNING) << "web0: the error callback of the startup script threw";
    } else if (Runtime* self = HostRuntimeOf()) {
      // What an app event callback let escape is an uncaught error like any
      // other (1604).
      self->ReportError(
          ErrorPayloadOf(isolate, context, try_catch.Exception()));
    } else {
      LOG(WARNING) << "web0: the app event callback of the startup script "
                      "threw";
    }
    try_catch.Reset();
  }
  AfterTask(isolate);
}

// static
AppEventPayload Runtime::ErrorPayloadOf(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        v8::Local<v8::Value> error) {
  AppEventPayload payload;
  payload.kind = AppEventKind::kError;
  payload.text = TextOf(isolate, error);
  // A runtime Error has no line of its own: its stack does.
  if (error->IsObject()) {
    v8::Local<v8::Value> stack;
    if (error.As<v8::Object>()
            ->Get(context, StringOf(isolate, "stack"))
            .ToLocal(&stack)) {
      payload.name = TextOf(isolate, stack);
    }
  }
  return payload;
}

void Runtime::ReportError(const AppEventPayload& payload) {
  if (!terminate_requested_.load() &&
      AppEvents::Get().HasSubscriber(AppEventKind::kError)) {
    // The delivery is a task of this thread: the callback runs on the next
    // turn, never under the code that failed (1604).
    AppEvents::Get().Deliver(payload);
    return;
  }
  // Nobody listens: the log has the error, as it had every uncaught one
  // before (1604).
  std::string text = payload.text;
  if (!payload.name.empty()) {
    text += "\n" + payload.name;
  }
  Say(text.empty() ? "an uncaught error of the startup script" : text, false,
      true);
}

void Runtime::FlushUnhandled() {
  if (reject_li_.empty() || !isolate_ || isolate_->IsExecutionTerminating()) {
    return;
  }
  std::vector<AppEventPayload> payload_li;
  payload_li.reserve(reject_li_.size());
  for (auto& reject : reject_li_) {
    payload_li.push_back(std::move(reject.payload));
  }
  reject_li_.clear();
  for (const AppEventPayload& payload : payload_li) {
    ReportError(payload);
  }
}

// static
void Runtime::OnPromiseReject(v8::PromiseRejectMessage message) {
  Runtime* self = HostRuntimeOf();
  if (!self || !self->isolate_) {
    return;
  }
  v8::Isolate* isolate = self->isolate_;
  switch (message.GetEvent()) {
    case v8::kPromiseRejectWithNoHandler: {
      // Nobody hears the rejection yet: its error is held until a task of
      // the runtime ends, where one still unhandled goes out as an `error`
      // event (1604).
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Context> context = self->context_.Get(isolate);
      if (context.IsEmpty()) {
        return;
      }
      v8::TryCatch try_catch(isolate);
      v8::Local<v8::Value> value = message.GetValue();
      AppEventPayload payload =
          value.IsEmpty()
              ? AppEventPayload()
              : ErrorPayloadOf(isolate, context, value);
      payload.kind = AppEventKind::kError;
      if (payload.text.empty()) {
        payload.text = "a promise was rejected without a reason";
      }
      self->reject_li_.push_back(
          {v8::Global<v8::Promise>(isolate, message.GetPromise()),
           std::move(payload)});
      break;
    }
    case v8::kPromiseHandlerAddedAfterReject: {
      // A handler came late: the rejection has somebody now.
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Promise> promise = message.GetPromise();
      std::erase_if(self->reject_li_,
                    [isolate, promise](const UnhandledReject& reject) {
                      return reject.promise.Get(isolate) == promise;
                    });
      break;
    }
    default:
      break;
  }
}

void Runtime::CallWith(const Call& call) {
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate_);
  std::vector<v8::Local<v8::Value>> arg_li;
  arg_li.reserve(call.arg_li.size());
  for (const v8::Global<v8::Value>& arg : call.arg_li) {
    arg_li.push_back(arg.Get(isolate_));
  }
  v8::Local<v8::Value> recv = v8::Undefined(isolate_);
  call.fn.Get(isolate_)
      ->Call(context, recv, arg_li.size(),
             arg_li.empty() ? nullptr : arg_li.data())
      .IsEmpty();
  if (try_catch.HasCaught()) {
    // What a timer let escape is an uncaught error (1604): the `error`
    // subscribers hear it, or the log has it as before.
    ReportError(ErrorPayloadOf(isolate_, context, try_catch.Exception()));
    try_catch.Reset();
  }
  // The task is over: a rejection that stayed unhandled goes out now (1604).
  FlushUnhandled();
}

int Runtime::AddTimer(const v8::FunctionCallbackInfo<v8::Value>& info,
                      bool interval) {
  if (isolate_->IsExecutionTerminating()) {
    return 0;
  }
  v8::Local<v8::Context> context = isolate_->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    isolate_->ThrowException(v8::Exception::TypeError(
        StringOf(isolate_, "wants a function as the first argument")));
    return 0;
  }
  int32_t delay = 0;
  if (info.Length() > 1 && !info[1]->Int32Value(context).To(&delay)) {
    // `valueOf` threw: the exception is the answer, and no timer is set.
    return 0;
  }
  delay = std::max<int32_t>(delay, 0);
  if (interval) {
    // A repeating timer of no delay would spin the thread.
    delay = std::max(delay, 1);
  }
  const int id = next_id_++;
  Call call;
  call.fn.Reset(isolate_, info[0].As<v8::Function>());
  for (int i = 2; i < info.Length(); ++i) {
    call.arg_li.emplace_back(isolate_, info[i]);
  }
  if (interval) {
    interval_li_.emplace(id, std::move(call));
    auto timer = std::make_unique<base::RepeatingTimer>();
    timer->Start(FROM_HERE, base::Milliseconds(delay),
                 base::BindRepeating(&Runtime::FireInterval,
                                     base::Unretained(this), id));
    interval_timer_li_.emplace(id, std::move(timer));
  } else {
    timeout_li_.emplace(id, std::move(call));
    auto timer = std::make_unique<base::OneShotTimer>();
    timer->Start(
        FROM_HERE, base::Milliseconds(delay),
        base::BindOnce(&Runtime::FireTimeout, base::Unretained(this), id));
    timeout_timer_li_.emplace(id, std::move(timer));
  }
  info.GetReturnValue().Set(id);
  return id;
}

void Runtime::FireTimeout(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  timeout_timer_li_.erase(id);
  auto node = timeout_li_.extract(id);
  if (node.empty()) {
    return;
  }
  Call call = std::move(node.mapped());
  CallWith(call);
}

void Runtime::FireInterval(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  auto at = interval_li_.find(id);
  if (at == interval_li_.end()) {
    return;
  }
  at->second.firing = true;
  CallWith(at->second);
  at->second.firing = false;
  if (at->second.cleared) {
    interval_li_.erase(at);
  }
}

void Runtime::ClearTimer(int id, bool interval) {
  if (interval) {
    interval_timer_li_.erase(id);
    auto at = interval_li_.find(id);
    if (at == interval_li_.end()) {
      return;
    }
    if (at->second.firing) {
      // The callback is on the stack: let it finish first.
      at->second.cleared = true;
    } else {
      interval_li_.erase(at);
    }
  } else {
    timeout_timer_li_.erase(id);
    timeout_li_.erase(id);
  }
}

Runtime* Runtime::Self(const v8::FunctionCallbackInfo<v8::Value>& info) {
  return static_cast<Runtime*>(info.Data().As<v8::External>()->Value(
      v8::kExternalPointerTypeTagDefault));
}

void Runtime::ConsoleInfo(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), false, false);
}

void Runtime::ConsoleWarn(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), true, false);
}

void Runtime::ConsoleError(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), false, true);
}

void Runtime::SetTimeout(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->AddTimer(info, false);
}

void Runtime::SetInterval(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->AddTimer(info, true);
}

void Runtime::ClearTimeout(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  int32_t id = 0;
  if (info.Length() > 0 &&
      info[0]->Int32Value(self->isolate_->GetCurrentContext()).To(&id)) {
    self->ClearTimer(id, false);
  }
}

void Runtime::ClearInterval(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  int32_t id = 0;
  if (info.Length() > 0 &&
      info[0]->Int32Value(self->isolate_->GetCurrentContext()).To(&id)) {
    self->ClearTimer(id, true);
  }
}

void Runtime::QueueMicrotask(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    self->isolate_->ThrowException(
        v8::Exception::TypeError(StringOf(self->isolate_, "wants a function")));
    return;
  }
  self->isolate_->GetCurrentContext()->GetMicrotaskQueue()->EnqueueMicrotask(
      self->isolate_, info[0].As<v8::Function>());
}

void Runtime::WindowOpen(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (!self->services_.open_window) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the platform has no windows")));
    return;
  }
  if (info.Length() < 1 || !info[0]->IsObject()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "open takes an object")));
    return;
  }
  v8::Local<v8::Object> options = info[0].As<v8::Object>();
  v8::Local<v8::Value> url;
  if (!options->Get(context, StringOf(isolate, "url")).ToLocal(&url) ||
      !url->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "open wants a url of the page")));
    return;
  }
  OpenWindowOptions ask;
  ask.url = TextOf(isolate, url);
  // The startup script is the host: it holds every capability, and no
  // capability of the window is beyond its range (1602).
  ask.caller_is_host = true;
  ask.caller_cap = AllCap();
  if (!ReadOpenOptions(isolate, context, options, &ask)) {
    return;
  }
  if (self->terminate_requested_.load()) {
    return;
  }

  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  const int open_id = self->next_open_++;
  self->open_li_.emplace(open_id, v8::Global<v8::Object>(isolate, resolver));
  self->services_.open_window.Run(
      ask,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::Opened, base::Unretained(self), open_id)));
  info.GetReturnValue().Set(promise);
}

// static
bool Runtime::ReadOpenOptions(v8::Isolate* isolate,
                              v8::Local<v8::Context> context,
                              v8::Local<v8::Object> options,
                              OpenWindowOptions* ask) {
  // The url, where the caller wrote one: `open` has checked its own, and the
  // `answer` of a `new_window` ask may leave it out and take the one of the
  // request (1604).
  v8::Local<v8::Value> url;
  if (!options->Get(context, StringOf(isolate, "url")).ToLocal(&url)) {
    return false;
  }
  if (!url->IsUndefined() && !url->IsNull()) {
    if (!url->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "url is a string")));
      return false;
    }
    ask->url = TextOf(isolate, url);
  }
  // A side or a switch the script leaves out is the default of the client.
  const auto number = [&](const char* name, int* out) {
    v8::Local<v8::Value> value;
    if (!options->Get(context, StringOf(isolate, name)).ToLocal(&value)) {
      return false;
    }
    if (value->IsUndefined() || value->IsNull()) {
      return true;
    }
    int32_t parsed = 0;
    if (!value->Int32Value(context).To(&parsed)) {
      return false;
    }
    *out = parsed;
    return true;
  };
  int width = 0;
  int height = 0;
  if (!number("width", &width) || !number("height", &height)) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "width and height are numbers")));
    return false;
  }
  if (width != 0 || height != 0) {
    ask->size = gfx::Size(width, height);
  }
  int32_t background = 0;
  int32_t show = 1;
  int32_t min_w = 0;
  int32_t min_h = 0;
  int32_t max_w = 0;
  int32_t max_h = 0;
  // The switches of the shape, as the page writes them (1303).
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  if (!web0::BuiltinShapeOf(isolate, context, options, &shape, &shape_have)) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "a window switch is a boolean")));
    return false;
  }
  ask->shape = shape;
  ask->shape_have = shape_have;
  // The kind of the window: an application window, unless the script names
  // another one, by the constant of the module or by the text it had before
  // the constants were here (1602).
  v8::Local<v8::Value> trust;
  if (!options->Get(context, StringOf(isolate, "trust")).ToLocal(&trust)) {
    return false;
  }
  if (!trust->IsUndefined() && !trust->IsNull()) {
    if (trust->IsNumber()) {
      int32_t value = 0;
      if (!trust->Int32Value(context).To(&value) ||
          (value != WEB0_PL_TRUST_APP && value != WEB0_PL_TRUST_WEB)) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "trust is TRUST_APP or TRUST_WEB")));
        return false;
      }
      ask->trust = value == WEB0_PL_TRUST_WEB ? WindowTrust::kWeb
                                              : WindowTrust::kApp;
    } else if (trust->IsString()) {
      const std::string name = TextOf(isolate, trust);
      if (name == "app") {
        ask->trust = WindowTrust::kApp;
      } else if (name == "web") {
        ask->trust = WindowTrust::kWeb;
      } else {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "trust is TRUST_APP or TRUST_WEB")));
        return false;
      }
    } else {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "trust is TRUST_APP or TRUST_WEB")));
      return false;
    }
  }
  // Where a top level navigation that leaves the trusted origins goes.
  v8::Local<v8::Value> nav;
  if (!options->Get(context, StringOf(isolate, "nav")).ToLocal(&nav)) {
    return false;
  }
  if (!nav->IsUndefined() && !nav->IsNull()) {
    if (nav->IsNumber()) {
      int32_t value = 0;
      if (!nav->Int32Value(context).To(&value) ||
          (value != WEB0_PL_NAV_EXTERNAL && value != WEB0_PL_NAV_DENY &&
           value != WEB0_PL_NAV_ALLOW)) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "nav is NAV_EXTERNAL, NAV_DENY or NAV_ALLOW")));
        return false;
      }
      ask->nav = value == WEB0_PL_NAV_ALLOW
                     ? NavPolicy::kAllow
                     : (value == WEB0_PL_NAV_DENY ? NavPolicy::kDeny
                                                  : NavPolicy::kExternal);
    } else if (nav->IsString()) {
      const std::string name = TextOf(isolate, nav);
      if (name == "external") {
        ask->nav = NavPolicy::kExternal;
      } else if (name == "deny") {
        ask->nav = NavPolicy::kDeny;
      } else if (name == "allow") {
        ask->nav = NavPolicy::kAllow;
      } else {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "nav is NAV_EXTERNAL, NAV_DENY or NAV_ALLOW")));
        return false;
      }
    } else {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "nav is NAV_EXTERNAL, NAV_DENY or NAV_ALLOW")));
      return false;
    }
  }
  // The rest of the options of 1303: the preset, the least and most size,
  // the position, the title, the color under the page, and the parent.
  const auto number32 = [&](const char* name, int32_t* out) {
    v8::Local<v8::Value> value;
    if (!options->Get(context, StringOf(isolate, name)).ToLocal(&value)) {
      return false;
    }
    if (value->IsUndefined() || value->IsNull()) {
      return true;
    }
    return value->Int32Value(context).To(out);
  };
  if (!number32("mode", &ask->mode) || !number32("background", &background) ||
      !number32("show", &show)) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "the options of a window are numbers")));
    return false;
  }
  if (number32("min_width", &min_w) && number32("min_height", &min_h) &&
      number32("max_width", &max_w) && number32("max_height", &max_h)) {
    ask->min_size = gfx::Size(min_w, min_h);
    ask->max_size = gfx::Size(max_w, max_h);
  } else {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "the sizes of a window are numbers")));
    return false;
  }
  v8::Local<v8::Value> x_value;
  if (options->Get(context, StringOf(isolate, "x")).ToLocal(&x_value)) {
    int32_t x = 0;
    int32_t y = 0;
    if (!x_value->IsUndefined() && !x_value->IsNull() &&
        number32("x", &x) && number32("y", &y)) {
      ask->origin = gfx::Point(x, y);
      ask->origin_have = true;
      ask->center = false;
    }
  } else {
    return false;
  }
  v8::Local<v8::Value> show_value;
  if (options->Get(context, StringOf(isolate, "show")).ToLocal(&show_value)) {
    if (!show_value->IsUndefined() && !show_value->IsNull()) {
      ask->show = show != 0;
    }
  } else {
    return false;
  }
  v8::Local<v8::Value> color_value;
  if (options->Get(context, StringOf(isolate, "background"))
          .ToLocal(&color_value)) {
    if (!color_value->IsUndefined() && !color_value->IsNull()) {
      ask->background = static_cast<uint32_t>(background);
      ask->background_have = true;
    }
  } else {
    return false;
  }
  v8::Local<v8::Value> title_value;
  if (options->Get(context, StringOf(isolate, "title")).ToLocal(&title_value)) {
    if (!title_value->IsUndefined() && !title_value->IsNull()) {
      if (!title_value->IsString()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "title is a string")));
        return false;
      }
      const std::string text = TextOf(isolate, title_value);
      ask->title = base::UTF8ToUTF16(text);
      ask->title_have = !text.empty();
    }
  } else {
    return false;
  }
  v8::Local<v8::Value> parent_value;
  if (options->Get(context, StringOf(isolate, "parent"))
          .ToLocal(&parent_value)) {
    if (!parent_value->IsUndefined() && !parent_value->IsNull()) {
      ask->parent = web0::BuiltinWindowIdOf(context, parent_value);
    }
  } else {
    return false;
  }
  // The capabilities of the window, where the script grants a set of its own.
  v8::Local<v8::Value> cap;
  if (!options->Get(context, StringOf(isolate, "cap_li")).ToLocal(&cap)) {
    return false;
  }
  if (!cap->IsUndefined() && !cap->IsNull()) {
    if (!cap->IsArray()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "cap_li is an array of capability names")));
      return false;
    }
    v8::Local<v8::Array> cap_li = cap.As<v8::Array>();
    std::vector<std::string> name_li;
    name_li.reserve(cap_li->Length());
    for (uint32_t at = 0; at < cap_li->Length(); ++at) {
      v8::Local<v8::Value> name;
      if (!cap_li->Get(context, at).ToLocal(&name)) {
        return false;
      }
      if (!name->IsString()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "cap_li is an array of capability names")));
        return false;
      }
      name_li.push_back(TextOf(isolate, name));
    }
    ask->cap_li = std::move(name_li);
  }
  return true;
}

v8::Local<v8::Array> Runtime::MakeArgLi(v8::Local<v8::Context> context) {
  v8::Local<v8::Array> array = v8::Array::New(isolate_, arg_li_.size());
  for (size_t at = 0; at < arg_li_.size(); ++at) {
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate_, arg_li_[at].data(),
                                 v8::NewStringType::kNormal,
                                 arg_li_[at].size())
             .ToLocal(&text)) {
      return array;
    }
    array->Set(context, static_cast<uint32_t>(at), text).Check();
  }
  array->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return array;
}

v8::MaybeLocal<v8::Value> Runtime::MakeBuiltinExport(
    std::string_view module,
    std::string_view name,
    v8::Local<v8::Context> context) {
  if (module == "window") {
    if (name == "open") {
      return MakeFunction(context, &Runtime::WindowOpen);
    }
    // The constants of the module (1303): the same numbers the ABI carries.
    if (const BuiltinConstant* constant = FindWindowConstant(name)) {
      return v8::Number::New(isolate_, constant->value);
    }
    // The capabilities of the platform, a synchronous snapshot of them.
    if (name == "cap") {
      return web0::BuiltinPlatformCap(
          isolate_, context, web0::HostService::Get().Capabilities());
    }
    // The window functions of 1303: the same service the pages run their
    // calls through, from this thread (1302).
    if (const BuiltinModule* builtin = FindBuiltin("window")) {
      for (const BuiltinExport& entry : builtin->export_li) {
        if (entry.name != name || entry.cap == 0) {
          continue;
        }
        v8::Local<v8::Function> function;
        if (!v8::Function::New(
                 context, &HostWindowOpCallback,
                 v8::External::New(isolate_, const_cast<BuiltinExport*>(&entry),
                                   v8::kExternalPointerTypeTagDefault))
                 .ToLocal(&function)) {
          return v8::MaybeLocal<v8::Value>();
        }
        return function;
      }
    }
    isolate_->ThrowException(v8::Exception::Error(
        StringOf(isolate_, kNoSuchExport)));
    return v8::MaybeLocal<v8::Value>();
  }
  if (module == "app") {
    if (name == "name") {
      return MakeFunction(context, &Runtime::AppName);
    }
    if (name == "loadPlugin") {
      return MakeFunction(context, &Runtime::AppLoadPlugin);
    }
    if (name == "allow") {
      return MakeFunction(context, &Runtime::AppAllow);
    }
    // The lifecycle of the application (1604): keep-alive, exit and the app
    // events, the main script alone.
    if (name == "keepAlive") {
      return MakeFunction(context, &Runtime::AppKeepAlive);
    }
    if (name == "exit") {
      return MakeFunction(context, &Runtime::AppExit);
    }
    if (name == "on") {
      return MakeFunction(context, &Runtime::AppOn);
    }
    if (name == "off") {
      return MakeFunction(context, &Runtime::AppOff);
    }
    if (name == "arg_li") {
      return MakeArgLi(context);
    }
    // The read-only constants of the client (1603).
    std::string text;
    if (name == "app_dir") {
      text = AppDir();
    } else if (name == "exe_dir") {
      text = ExeDir();
    } else if (name == "version") {
      text = ClientVersion();
    } else {
      isolate_->ThrowException(v8::Exception::Error(
          StringOf(isolate_, kNoSuchExport)));
      return v8::MaybeLocal<v8::Value>();
    }
    v8::Local<v8::String> value;
    if (!v8::String::NewFromUtf8(isolate_, text.data(),
                                 v8::NewStringType::kNormal, text.size())
             .ToLocal(&value)) {
      return v8::MaybeLocal<v8::Value>();
    }
    return value;
  }
  isolate_->ThrowException(v8::Exception::Error(
      StringOf(isolate_, kNoSuchExport)));
  return v8::MaybeLocal<v8::Value>();
}

Runtime::PluginState Runtime::PluginStateOf(std::string_view name) const {
  // A load on its way makes every plugin module wait: the table it appends to
  // is the one a bind would read (1609).
  if (!plugin_wait_li_.empty()) {
    return PluginState::kLoading;
  }
  return plugin_allow_li_.contains(name) ? PluginState::kLoaded
                                         : PluginState::kNone;
}

PluginContext* Runtime::plugin_context() {
  // The context comes with the first plugin module, not with the runtime: the
  // table of the plugins only freezes once a function of it is bound, and
  // `loadPlugin` appends to it until then (1609).
  if (!plugin_context_) {
    plugin_context_ = std::make_unique<PluginContext>(
        isolate_, context_.Get(isolate_), url::Origin::Create(GURL(kAppUrl)),
        base::SingleThreadTaskRunner::GetCurrentDefault(),
        web0::CallerKind::kHost, 0, 0);
  }
  return plugin_context_.get();
}

// static
void Runtime::AppName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "name takes a string")));
    return;
  }
  if (HasWindow()) {
    ThrowStateError(isolate, isolate->GetCurrentContext());
    return;
  }
  const std::string name = TextOf(isolate, info[0]);
  SetClientName(name);
  self->services_.update_name.Run(name);
}

// static
void Runtime::AppLoadPlugin(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsArray()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "loadPlugin takes an array of names")));
    return;
  }
  if (HasWindow()) {
    ThrowStateError(isolate, context);
    return;
  }
  // The table of the plugins does not move once a module bound a function of
  // it (1609): a load now would leave the functions that are there naming a
  // table that moved.
  if (self->plugin_context_) {
    ThrowNamed(isolate, context, "StateError",
               "a plugin module is imported already");
    return;
  }
  v8::Local<v8::Array> ask = info[0].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "a plugin name is a string")));
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  const int load_id = self->next_plugin_load_++;
  self->plugin_li_.emplace(load_id,
                           v8::Global<v8::Object>(isolate, resolver));
  // No module of these names is importable until the load came back: a table
  // that is still growing is no table to bind (1609).
  for (const std::string& name : name_li) {
    ++self->plugin_wait_li_[name];
  }
  std::vector<std::string> wait_li = name_li;
  self->services_.load_plugin.Run(
      name_li,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::PluginsLoaded, base::Unretained(self),
                         load_id, std::move(wait_li))));
  info.GetReturnValue().Set(promise);
}

// static
void Runtime::AppAllow(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsArray()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "allow takes an origin and an array of names")));
    return;
  }
  if (HasWindow()) {
    ThrowStateError(isolate, context);
    return;
  }
  const std::string origin = TextOf(isolate, info[0]);
  v8::Local<v8::Array> ask = info[1].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "a name of allow is a string")));
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  std::string error;
  if (!AddPolicyRule(origin, name_li, &error)) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, error.c_str())));
  }
}

// static
void Runtime::AppKeepAlive(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  bool on = false;
  if (info.Length() < 1 || !info[0]->IsBoolean()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "keepAlive takes a boolean")));
    return;
  }
  on = info[0]->BooleanValue(isolate);
  if (self->terminate_requested_.load() || !self->services_.keep_alive) {
    return;
  }
  // The keep-alive lives on the UI thread: a source is one call there,
  // whatever the windows are (1604).
  self->services_.keep_alive.Run(on);
}

// static
void Runtime::AppExit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  int32_t code = 0;
  if (info.Length() > 0 && !info[0]->Int32Value(context).To(&code)) {
    // `valueOf` threw: the exception is the answer.
    return;
  }
  if (self->terminate_requested_.load() || !self->services_.exit_app) {
    return;
  }
  // The exit skips `before_quit`, and the code is the one the script gave
  // (1604).
  self->services_.exit_app.Run(code);
}

// static
void Runtime::AppOn(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[1]->IsFunction()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "on takes the names of the events and a function")));
    return;
  }
  // One name, or an array of them, as the `on` of `web0:window` takes the
  // kinds (1303). The vocabulary is closed: an unknown name is a TypeError,
  // never a subscription to nothing (1604).
  uint32_t mask = 0;
  bool names_ok = info[0]->IsString();
  if (names_ok) {
    const std::optional<AppEventKind> kind =
        AppEventOfName(TextOf(isolate, info[0]));
    if (!kind) {
      names_ok = false;
    } else {
      mask = AppEventBit(*kind);
    }
  } else if (info[0]->IsArray()) {
    names_ok = true;
    v8::Local<v8::Array> name_li = info[0].As<v8::Array>();
    for (uint32_t at = 0; at < name_li->Length() && names_ok; ++at) {
      v8::Local<v8::Value> name;
      if (!name_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
        names_ok = false;
        break;
      }
      const std::optional<AppEventKind> kind = AppEventOfName(TextOf(isolate, name));
      if (!kind) {
        names_ok = false;
        break;
      }
      mask |= AppEventBit(*kind);
    }
  }
  if (!names_ok) {
    isolate->ThrowException(v8::Exception::TypeError(StringOf(
        isolate, "on takes the names of the app events and a function")));
    return;
  }
  // An empty list names no event: the subscription would watch nothing, and
  // the script would hear of it as a hub that is gone (1604).
  if (mask == 0) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "on takes at least one app event")));
    return;
  }
  auto* event = new HostAppEvent();
  event->fn.Reset(isolate, info[1].As<v8::Function>());
  AppEventCallback callback;
  callback.data = event;
  callback.call = &HostAppEventMarker;
  callback.drop = &DropHostAppEvent;
  const uint64_t subscription = AppEvents::Get().Subscribe(mask, callback);
  if (subscription == 0) {
    event->fn.Reset();
    delete event;
    isolate->ThrowException(v8::Exception::Error(
        StringOf(isolate, kScriptGone)));
    return;
  }
  info.GetReturnValue().Set(
      v8::Number::New(isolate, static_cast<double>(subscription)));
}

// static
void Runtime::AppOff(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  uint64_t subscription = 0;
  if (info.Length() < 1 ||
      !web0::SafeSubscriptionId(isolate, info[0], &subscription)) {
    return;
  }
  AppEvents::Get().Unsubscribe(subscription);
  info.GetReturnValue().Set(v8::Undefined(isolate));
}

// static
void Runtime::AppNewWindowAnswer(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  Runtime* self = HostRuntimeOf();
  if (!self || request == 0) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  OpenWindowOptions ask;
  bool open = false;
  if (info.Length() > 0 && !info[0]->IsNull() && !info[0]->IsUndefined()) {
    if (!info[0]->IsObject()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "answer takes the options of open, or null")));
      return;
    }
    // The options of `open`, read here where the isolate is: the UI thread
    // takes the ask as it is (1604). A bad option is a TypeError of the
    // script, and the ask stays pending for its deadline.
    if (!ReadOpenOptions(isolate, context, info[0].As<v8::Object>(), &ask)) {
      return;
    }
    open = true;
  }
  if (self->terminate_requested_.load() || !self->services_.new_window_answer) {
    return;
  }
  // The verdict lands on the ask before the UI thread hears of it: an
  // accepted ask is the one that makes a window, a refused one is a no, and
  // the first verdict wins over the deadline (1604).
  AppEvents::Get().AnswerAsk(request, open);
  self->services_.new_window_answer.Run(request, open, ask);
}

// static
void Runtime::AppPreventQuit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  if (request != 0) {
    AppEvents::Get().AnswerAsk(request, false);
  }
}

void Runtime::PluginsLoaded(int load_id,
                            const std::vector<std::string>& name_li,
                            PluginLoadResult result) {
  // The names are on their way no more: the modules of the ones that loaded
  // are importable from here (1609).
  for (const std::string& name : name_li) {
    const auto at = plugin_wait_li_.find(name);
    if (at == plugin_wait_li_.end()) {
      continue;
    }
    if (--at->second == 0) {
      plugin_wait_li_.erase(at);
    }
    if (result.error.empty()) {
      plugin_allow_li_.insert(name);
    }
  }
  SettlePromise(plugin_li_, load_id, result.error,
                [](v8::Isolate* isolate, v8::Local<v8::Context>) {
                  return v8::Undefined(isolate);
                });
}

void Runtime::Opened(int open_id, OpenWindowResult result) {
  SettlePromise(open_li_, open_id, result.error,
                [&](v8::Isolate* isolate, v8::Local<v8::Context> context) {
                  // The opaque handle of the window: the id lives in the
                  // private slots of the object, where the functions of the
                  // module read it and JS cannot (1303).
                  return web0::BuiltinWindowHandle(isolate, context, result.id,
                                                   result.generation);
                });
}

void Runtime::SettlePromise(
    std::map<int, v8::Global<v8::Object>>& promise_li,
    int id,
    std::string_view error,
    base::FunctionRef<v8::Local<v8::Value>(v8::Isolate*,
                                          v8::Local<v8::Context>)> value_of) {
  const auto at = promise_li.find(id);
  if (at == promise_li.end() || !isolate_) {
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Promise::Resolver> resolver =
      v8::Local<v8::Promise::Resolver>::Cast(at->second.Get(isolate_));
  if (error.empty()) {
    resolver->Resolve(context, value_of(isolate_, context)).Check();
  } else {
    resolver
        ->Reject(context, v8::Exception::Error(StringOf(isolate_, error)))
        .Check();
  }
  promise_li.erase(at);
  if (!terminate_requested_.load()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
  FlushUnhandled();
}

void Runtime::InitImportMeta(v8::Local<v8::Context> context,
                             v8::Local<v8::Module> module,
                             v8::Local<v8::Object> meta) {
  meta->Set(context, StringOf(v8::Isolate::GetCurrent(), "url"),
            module->GetResourceName())
      .Check();
}

}  // namespace web0::host
