#include "web0/plugin/plugin_context.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-value-serializer.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

// The state of one event of a builtin subscription (1603). The host drops it
// on the thread of the context, once; the function of the page goes there.
struct BuiltinEvent {
  PluginContext* self = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;
  v8::Global<v8::Function> fn;
};

// One subscription of the message channel (1303): the channels the page
// watches, and the function it runs for each. The subscription lives in the
// context alone: the messages of a page arrive on the thread of the page,
// through the `__web0Msg` the client installed, and the host service has no
// part in them.
struct BuiltinMsg {
  PluginContext* self = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;
  // The id of the subscription, from the space of the ids of the service, so
  // one `off` answers a subscription of the events and one of the messages
  // alike without a second table of ids.
  uint64_t id = 0;
  std::vector<std::string> channel_li;
  v8::Global<v8::Function> fn;
};

// The waker of the builtin calls of a context: where a wake posts the drain,
// and the flag that says the context is still there.
struct BuiltinWake {
  PluginContext* context = nullptr;
  std::weak_ptr<std::atomic<bool>> alive;
  scoped_refptr<base::SequencedTaskRunner> runner;
  std::atomic<bool> posted{false};
};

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

base::Lock& WakeLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

std::map<uint64_t, std::shared_ptr<BuiltinWake>>& WakeLi() {
  static base::NoDestructor<std::map<uint64_t, std::shared_ptr<BuiltinWake>>>
      wake_li;
  return *wake_li;
}

void RegisterBuiltinWake(uint64_t id,
                         PluginContext* context,
                         std::shared_ptr<std::atomic<bool>> alive,
                         scoped_refptr<base::SequencedTaskRunner> runner) {
  auto wake = std::make_shared<BuiltinWake>();
  wake->context = context;
  wake->alive = std::move(alive);
  wake->runner = std::move(runner);
  base::AutoLock lock(WakeLock());
  WakeLi().insert_or_assign(id, std::move(wake));
}

void UnregisterBuiltinWake(uint64_t id) {
  base::AutoLock lock(WakeLock());
  WakeLi().erase(id);
}

// The bits of the caller kinds of the builtin table (1603).
uint32_t CallerBitsOf(CallerKind kind) {
  switch (kind) {
    case CallerKind::kHost:
      return kCallerMain;
    case CallerKind::kPage:
      return kCallerPage;
    case CallerKind::kWorker:
      return kCallerWorker;
  }
  return 0;
}

// The `name` property of an error the host makes for a refused call.
const char* BuiltinErrorName(web0_pl_status_t status) {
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

// What the error of a refused call says: the window and the reason the UI
// thread gave. The name goes into the message alone where it is one: an error
// of the default kind already reads "Error".
std::string BuiltinErrorText(web0_pl_status_t status,
                             const HostResult& result) {
  const char* name = BuiltinErrorName(status);
  std::string text;
  if (std::string_view(name) != "Error") {
    text.append(name);
    text.append(": ");
  }
  text.append(result.message.empty() ? "the call was refused" : result.message);
  if (result.window_id != 0) {
    text.append(" (window ");
    text.append(std::to_string(result.window_id));
    text.append(")");
  }
  return text;
}

v8::Local<v8::Value> NamedError(v8::Isolate* isolate,
                                v8::Local<v8::Context> context,
                                std::string_view name,
                                std::string_view text) {
  v8::Local<v8::Value> error =
      v8::Exception::Error(StringOf(isolate, text));
  error.As<v8::Object>()
      ->Set(context, StringOf(isolate, "name"), StringOf(isolate, name))
      .Check();
  return error;
}

// A UTF-8 string of `text`, as a value of JS.
v8::MaybeLocal<v8::String> Utf8(v8::Isolate* isolate, std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.data(),
                                 v8::NewStringType::kNormal, text.size());
}

// The ask of `open` of a page (1603): the URL, the content size, and the
// capabilities of the new window, never more than the caller holds.
bool OpenOptionsOf(v8::Isolate* isolate,
                   v8::Local<v8::Context> context,
                   const v8::FunctionCallbackInfo<v8::Value>& info,
                   uint32_t caller_grant,
                   WindowOp* op,
                   std::string* error) {
  if (info.Length() < 1 || !info[0]->IsObject()) {
    *error = "open takes an object";
    return false;
  }
  v8::Local<v8::Object> options = info[0].As<v8::Object>();
  v8::Local<v8::Value> url;
  if (!options->Get(context, StringOf(isolate, "url")).ToLocal(&url) ||
      !url->IsString()) {
    *error = "open wants a url of the page";
    return false;
  }
  v8::String::Utf8Value url_text(isolate, url);
  if (!*url_text) {
    *error = "open wants a shorter url";
    return false;
  }
  op->url.assign(*url_text, url_text.length());
  // An application page gets the capabilities of the app unless the page
  // grants a set of its own, and never more than the caller holds.
  op->cap = AppPageCap() & caller_grant;
  op->trust = WEB0_PL_TRUST_APP;
  op->nav = WEB0_PL_NAV_EXTERNAL;
  const auto number = [&](const char* name, int32_t* out) {
    v8::Local<v8::Value> value;
    if (!options->Get(context, StringOf(isolate, name)).ToLocal(&value)) {
      return false;
    }
    if (value->IsUndefined() || value->IsNull()) {
      return true;
    }
    return value->Int32Value(context).To(out);
  };
  // A switch the options wrote is a bit of the shape, as `shapeSet` names
  // them, and the preset of the ask is a number (1303). What the shape and
  // the trust make of each other, the UI thread checks.
  if (!BuiltinShapeOf(isolate, context, options, &op->shape, &op->shape_have)) {
    *error = "a window switch is a boolean";
    return false;
  }
  if (!number("mode", &op->mode)) {
    *error = "mode is a number the module names";
    return false;
  }
  if (!number("trust", &op->trust) || !number("nav", &op->nav)) {
    *error = "trust and nav are numbers the module names";
    return false;
  }
  int32_t width = 0;
  int32_t height = 0;
  if (!number("width", &width) || !number("height", &height)) {
    *error = "width and height are numbers";
    return false;
  }
  op->bounds.width = width > 0 ? width : 0;
  op->bounds.height = height > 0 ? height : 0;
  int32_t min_w = 0;
  int32_t min_h = 0;
  int32_t max_w = 0;
  int32_t max_h = 0;
  if (!number("min_width", &min_w) || !number("min_height", &min_h) ||
      !number("max_width", &max_w) || !number("max_height", &max_h)) {
    *error = "the sizes of a window are numbers";
    return false;
  }
  op->limit = HostRect{min_w, min_h, max_w, max_h};
  int32_t x = 0;
  int32_t y = 0;
  int32_t center = 1;
  if (!number("x", &x) || !number("y", &y) || !number("center", &center)) {
    *error = "x, y and center are numbers";
    return false;
  }
  v8::Local<v8::Value> origin;
  if (!options->Get(context, StringOf(isolate, "x")).ToLocal(&origin)) {
    return false;
  }
  op->origin_have = !origin->IsUndefined() && !origin->IsNull();
  op->origin = HostRect{x, y, 0, 0};
  op->center = center != 0;
  int32_t background = 0;
  if (!number("background", &background)) {
    *error = "background is a number of 0xRRGGBBAA";
    return false;
  }
  v8::Local<v8::Value> color;
  if (!options->Get(context, StringOf(isolate, "background")).ToLocal(&color)) {
    return false;
  }
  op->background = static_cast<uint32_t>(background);
  op->background_have = !color->IsUndefined() && !color->IsNull();
  int32_t show = 1;
  if (!number("show", &show)) {
    *error = "show is a boolean";
    return false;
  }
  op->show = show != 0;
  v8::Local<v8::Value> parent_value;
  if (!options->Get(context, StringOf(isolate, "parent"))
           .ToLocal(&parent_value)) {
    return false;
  }
  if (!parent_value->IsUndefined() && !parent_value->IsNull()) {
    op->parent = BuiltinWindowIdOf(context, parent_value);
  }
  v8::Local<v8::Value> title;
  if (!options->Get(context, StringOf(isolate, "title")).ToLocal(&title)) {
    return false;
  }
  if (!title->IsUndefined() && !title->IsNull()) {
    if (!title->IsString()) {
      *error = "title is a string";
      return false;
    }
    v8::String::Utf8Value title_text(isolate, title);
    if (!*title_text) {
      *error = "title is too long";
      return false;
    }
    op->window_title.assign(*title_text, title_text.length());
  }
  v8::Local<v8::Value> cap;
  if (!options->Get(context, StringOf(isolate, "cap_li")).ToLocal(&cap)) {
    return false;
  }
  if (!cap->IsUndefined() && !cap->IsNull()) {
    if (!cap->IsArray()) {
      *error = "cap_li is an array of capability names";
      return false;
    }
    v8::Local<v8::Array> cap_li = cap.As<v8::Array>();
    std::vector<std::string> name_li;
    name_li.reserve(cap_li->Length());
    for (uint32_t at = 0; at < cap_li->Length(); ++at) {
      v8::Local<v8::Value> name;
      if (!cap_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
        *error = "cap_li is an array of capability names";
        return false;
      }
      v8::String::Utf8Value name_text(isolate, name);
      if (!*name_text) {
        *error = "a name of cap_li is too long";
        return false;
      }
      name_li.emplace_back(*name_text, name_text.length());
    }
    CapSet grant = kNoCap;
    if (!ParseCapLi(name_li, &grant, error)) {
      return false;
    }
    // Defense in depth: the UI checks the subset again, and a page never
    // hands a window a capability it does not hold.
    op->cap = grant & caller_grant;
  }
  return true;
}

// The wake the host hands a plugin: an id of the process, and the post of one
// poll on the sequence of its context (0306). It runs on whatever thread the
// plugin woke from.
void WakeWaker(uint64_t ctx) {
  AsyncTable::Wake(ctx);
}

// The text of a rejection the host makes for a poll that is no value.
std::string_view StatusText(web0_pl_status_t status) {
  switch (status) {
    case WEB0_PL_THROW:
      return "the plugin threw";
    case WEB0_PL_ERR_CLOSED:
      return "the resource is closed";
    case WEB0_PL_ERR_BORROW:
      return "the resource is borrowed";
    case WEB0_PL_ERR_ABI:
      return "the plugin and this client do not share an ABI";
    case WEB0_PL_ERR_ARG:
      return "the plugin was given an argument it does not take";
    default:
      return "the plugin failed";
  }
}

// Settles `resolver` with the value or the exception of a poll, and answers
// whether V8 took it. Settling runs no microtask, as ScriptPromiseResolver
// does: the checkpoint of a wake task comes after it, and a call settles the
// promise by hand. A refusal leaves an exception pending: `rethrow` gives it to
// the call under way, else this catch drops it.
bool SettleResolver(v8::Isolate* isolate,
                    v8::Local<v8::Context> context,
                    v8::Local<v8::Promise::Resolver> resolver,
                    v8::Local<v8::Value> outcome,
                    bool resolved,
                    bool rethrow) {
  v8::TryCatch try_catch(isolate);
  {
    v8::MicrotasksScope microtasks(context,
                                   v8::MicrotasksScope::kDoNotRunMicrotasks);
    const v8::Maybe<bool> done =
        resolved ? resolver->Resolve(context, outcome)
                 : resolver->Reject(context, outcome);
    if (done.FromMaybe(false) && !try_catch.HasCaught()) {
      return true;
    }
  }
  if (rethrow) {
    if (try_catch.HasCaught()) {
      try_catch.ReThrow();
    } else {
      isolate->ThrowException(
          v8::Exception::Error(StringOf(isolate, "the promise did not settle")));
    }
  }
  return false;
}

// The delegate of the serializer of a host message (1303). The channel of
// the messages passes values the structured clone of V8 takes and nothing
// else: no transfer, no host object, no SharedArrayBuffer. The one thing the
// delegate has to answer is the refusal, which is a TypeError the page reads.
class MsgCloneDelegate final : public v8::ValueSerializer::Delegate {
 public:
  void ThrowDataCloneError(v8::Local<v8::String> message) override {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    isolate->ThrowException(
        v8::Exception::TypeError(v8::Local<v8::String>(message)));
  }
};

}  // namespace

// The bytes of `value`, as the structured clone of V8 makes them. False where
// the value cannot go, with the TypeError of the refusal pending (1303).
bool SerializeMsgValue(v8::Isolate* isolate,
                       v8::Local<v8::Context> context,
                       v8::Local<v8::Value> value,
                       std::vector<uint8_t>* out) {
  MsgCloneDelegate delegate;
  v8::ValueSerializer serializer(isolate, &delegate);
  serializer.WriteHeader();
  if (!serializer.WriteValue(context, value).FromMaybe(false)) {
    return false;
  }
  // The buffer of the serializer goes with the bytes: the copy is the price
  // of a message the channel may hand to another thread.
  const std::pair<uint8_t*, size_t> raw = serializer.Release();
  out->assign(raw.first, UNSAFE_BUFFERS(raw.first + raw.second));
  // The default allocator of a serializer is the stdlib's.
  free(raw.first);
  return true;
}

// The value the bytes of a host message carry, in the context that receives
// it. False where the bytes are no message of the channel: a message that
// cannot be read is dropped, never thrown into the page (1303).
bool DeserializeMsgValue(v8::Isolate* isolate,
                         v8::Local<v8::Context> context,
                         const std::vector<uint8_t>& bytes,
                         v8::Local<v8::Value>* out) {
  v8::ValueDeserializer deserializer(isolate, bytes.data(), bytes.size());
  if (!deserializer.ReadHeader(context).FromMaybe(false)) {
    return false;
  }
  return deserializer.ReadValue(context).ToLocal(out);
}

// The names of the channels an `onMsg` or an `onHostMsg` watches: a string,
// or an array of them. False where one of them is not a string.
bool ChannelNamesOf(v8::Isolate* isolate,
                    v8::Local<v8::Context> context,
                    v8::Local<v8::Value> value,
                    std::vector<std::string>* out) {
  if (value->IsString()) {
    v8::String::Utf8Value name(isolate, value);
    if (!*name) {
      return false;
    }
    out->emplace_back(*name, name.length());
    return true;
  }
  if (!value->IsArray()) {
    return false;
  }
  v8::Local<v8::Array> names = value.As<v8::Array>();
  out->reserve(names->Length());
  for (uint32_t at = 0; at < names->Length(); ++at) {
    v8::Local<v8::Value> name;
    if (!names->Get(context, at).ToLocal(&name) || !name->IsString()) {
      return false;
    }
    v8::String::Utf8Value text(isolate, name);
    if (!*text) {
      return false;
    }
    out->emplace_back(*text, text.length());
  }
  return !out->empty();
}

// The private slots of a window handle: JS cannot read or write them, and
// the names are the keys of the process-wide table of the private names.
constexpr std::string_view kWinIdSlot = "web0:window:id";
constexpr std::string_view kWinGenerationSlot = "web0:window:generation";

v8::Local<v8::Value> BuiltinWindowHandle(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        int64_t window_id,
                                        uint32_t generation) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  v8::Local<v8::Private> id_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinIdSlot));
  object->SetPrivate(context, id_key,
                     v8::Number::New(isolate, static_cast<double>(window_id)))
      .Check();
  v8::Local<v8::Private> generation_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinGenerationSlot));
  object->SetPrivate(context, generation_key,
                     v8::Number::New(isolate, generation))
      .Check();
  return object;
}

// The window a handle names: the id of the private slot, or, for a plain
// number or an object with an `id` (the handles of an older page), that
// value. 0 for no value, which is the window the context speaks for.
int64_t BuiltinWindowIdOf(v8::Local<v8::Context> context,
                          v8::Local<v8::Value> value) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  if (value->IsObject()) {
    v8::Local<v8::Private> id_key =
        v8::Private::ForApi(isolate, StringOf(isolate, kWinIdSlot));
    v8::Local<v8::Value> id;
    if (value.As<v8::Object>()
            ->GetPrivate(context, id_key)
            .ToLocal(&id) &&
        id->IsNumber()) {
      int64_t number = 0;
      return id->IntegerValue(context).To(&number) ? number : 0;
    }
  }
  if (value->IsNumber()) {
    int64_t id = 0;
    return value->IntegerValue(context).To(&id) ? id : 0;
  }
  if (!value->IsObject()) {
    return 0;
  }
  v8::Local<v8::Value> id;
  if (!value.As<v8::Object>()
           ->Get(context, StringOf(isolate, "id"))
           .ToLocal(&id) ||
      !id->IsNumber()) {
    return 0;
  }
  int64_t number = 0;
  return id->IntegerValue(context).To(&number) ? number : 0;
}

v8::Local<v8::Value> BuiltinPlatformCap(v8::Isolate* isolate,
                                      v8::Local<v8::Context> context,
                                      uint32_t bits) {
  constexpr struct {
    const char* name;
    uint32_t bit;
  } kCapKeyLi[] = {
      {"multi_window", WEB0_PL_WINCAP_MULTI_WINDOW},
      {"frameless", WEB0_PL_WINCAP_FRAMELESS},
      {"transparent", WEB0_PL_WINCAP_TRANSPARENT},
      {"on_top", WEB0_PL_WINCAP_ON_TOP},
      {"skip_taskbar", WEB0_PL_WINCAP_SKIP_TASKBAR},
      {"ignore_mouse", WEB0_PL_WINCAP_IGNORE_MOUSE},
      {"forward_mouse", WEB0_PL_WINCAP_FORWARD_MOUSE},
      {"move", WEB0_PL_WINCAP_MOVE},
      {"drag", WEB0_PL_WINCAP_DRAG},
      {"tray", WEB0_PL_WINCAP_TRAY},
      {"live_shape", WEB0_PL_WINCAP_LIVE_SHAPE},
      {"show_hide", WEB0_PL_WINCAP_SHOW_HIDE},
  };
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  for (const auto& key : kCapKeyLi) {
    object->Set(context, StringOf(isolate, key.name),
                v8::Boolean::New(isolate, (bits & key.bit) != 0))
        .Check();
  }
  object->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return object;
}

// The shape bits `shapeSet` names: every key written is a bit of the shape,
// and a bit of `shape_have`, so a switch left out stays what it was.
constexpr struct {
  const char* name;
  uint32_t bit;
} kShapeKeyLi[] = {
    {"frameless", WEB0_PL_SHAPE_FRAMELESS},
    {"transparent", WEB0_PL_SHAPE_TRANSPARENT},
    {"on_top", WEB0_PL_SHAPE_ON_TOP},
    {"fullscreen", WEB0_PL_SHAPE_FULLSCREEN},
    {"resizable", WEB0_PL_SHAPE_RESIZABLE},
    {"decorated", WEB0_PL_SHAPE_DECORATED},
    {"accept_events", WEB0_PL_SHAPE_ACCEPT_EVENTS},
    {"forward_mouse", WEB0_PL_SHAPE_FORWARD_MOUSE},
    {"focusable", WEB0_PL_SHAPE_FOCUSABLE},
};

bool BuiltinShapeOf(v8::Isolate* isolate,
             v8::Local<v8::Context> context,
             v8::Local<v8::Value> value,
             uint32_t* shape,
             uint32_t* shape_have) {
  if (!value->IsObject()) {
    return false;
  }
  v8::Local<v8::Object> object = value.As<v8::Object>();
  *shape = 0;
  *shape_have = 0;
  for (const auto& key : kShapeKeyLi) {
    v8::Local<v8::Value> flag;
    if (!object->Get(context, StringOf(isolate, key.name)).ToLocal(&flag)) {
      return false;
    }
    if (flag->IsUndefined() || flag->IsNull()) {
      continue;
    }
    if (!flag->IsBoolean()) {
      return false;
    }
    *shape_have |= key.bit;
    if (flag->BooleanValue(isolate)) {
      *shape |= key.bit;
    }
  }
  return true;
}


// The rectangle a result carries, as the object `bounds` answers with.
v8::Local<v8::Object> BuiltinRectValue(v8::Isolate* isolate,
                                       v8::Local<v8::Context> context,
                                       const web0_pl_rect_t& rect) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  object->Set(context, StringOf(isolate, "x"),
              v8::Number::New(isolate, rect.x)).Check();
  object->Set(context, StringOf(isolate, "y"),
              v8::Number::New(isolate, rect.y)).Check();
  object->Set(context, StringOf(isolate, "width"),
              v8::Number::New(isolate, rect.width)).Check();
  object->Set(context, StringOf(isolate, "height"),
              v8::Number::New(isolate, rect.height)).Check();
  return object;
}

// The answer of the `prevent` of a close callback: the ask of the close is
// prevented, and the window stays (1303). The data of the function is the id
// of the ask, as a word: a callback that keeps the function past the life of
// its subscription names an ask the service has decided already, which hears
// nothing. The pages and the startup script share it (1303).
void BuiltinPreventClose(const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = reinterpret_cast<uint64_t>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
  if (request != 0) {
    HostService::Get().PreventClose(request);
  }
}

// The window id at `at`, where the call names one; 0 where it does not.
int64_t BuiltinWindowIdArg(v8::Local<v8::Context> context,
                           const v8::FunctionCallbackInfo<v8::Value>& info,
                           int at) {
  return at < info.Length() ? BuiltinWindowIdOf(context, info[at]) : 0;
}

bool BuiltinIntArg(v8::Local<v8::Context> context,
                   const v8::FunctionCallbackInfo<v8::Value>& info,
                   int at,
                   int32_t* out) {
  return at < info.Length() && info[at]->Int32Value(context).To(out);
}

bool BuiltinNumberArg(v8::Local<v8::Context> context,
                      const v8::FunctionCallbackInfo<v8::Value>& info,
                      int at,
                      double* out) {
  return at < info.Length() && info[at]->NumberValue(context).To(out);
}

bool BuiltinBoolArg(const v8::FunctionCallbackInfo<v8::Value>& info,
                    int at,
                    bool* out) {
  if (at >= info.Length() || !info[at]->IsBoolean()) {
    return false;
  }
  *out = info[at]->BooleanValue(info.GetIsolate());
  return true;
}

// The kinds of events an `on` names, and their mask of the ABI.
constexpr struct {
  const char* name;
  int32_t kind;
} kEventKeyLi[] = {
    {"moved", WEB0_PL_EVENT_MOVED},
    {"resized", WEB0_PL_EVENT_RESIZED},
    {"focused", WEB0_PL_EVENT_FOCUSED},
    {"blurred", WEB0_PL_EVENT_BLURRED},
    {"closed", WEB0_PL_EVENT_CLOSED},
    {"shown", WEB0_PL_EVENT_SHOWN},
    {"hidden", WEB0_PL_EVENT_HIDDEN},
    {"ready", WEB0_PL_EVENT_READY},
    {"close", WEB0_PL_EVENT_CLOSE},
    {"title", WEB0_PL_EVENT_TITLE},
    {"unresponsive", WEB0_PL_EVENT_UNRESPONSIVE},
};

// The kinds of events an `on` names: the mask of the ABI, or the names of the
// kinds in an array. The pages and the startup script share it (1303).
bool BuiltinEventMaskOf(v8::Isolate* isolate,
                        v8::Local<v8::Context> context,
                        v8::Local<v8::Value> value,
                        uint32_t* mask) {
  if (value->IsNumber()) {
    int32_t number = 0;
    if (!value->Int32Value(context).To(&number)) {
      return false;
    }
    *mask = static_cast<uint32_t>(number);
    return true;
  }
  if (!value->IsArray()) {
    return false;
  }
  v8::Local<v8::Array> name_li = value.As<v8::Array>();
  uint32_t bits = 0;
  for (uint32_t at = 0; at < name_li->Length(); ++at) {
    v8::Local<v8::Value> name;
    if (!name_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
      return false;
    }
    v8::String::Utf8Value text(isolate, name);
    if (!*text) {
      return false;
    }
    const std::string_view name_text(*text, text.length());
    const auto found = std::find_if(
        std::begin(kEventKeyLi), std::end(kEventKeyLi),
        [name_text](const auto& entry) { return name_text == entry.name; });
    if (found == std::end(kEventKeyLi)) {
      return false;
    }
    bits |= 1u << found->kind;
  }
  *mask = bits;
  return true;
}

// The object of one event of a window, as the page and the startup script
// read it (1303): the kind, the window, the snapshot of the state, and, for
// a close ask, the function that prevents it as the second argument. Answers
// how many arguments the callback takes.
int BuiltinEventArgs(v8::Isolate* isolate,
                     v8::Local<v8::Context> context,
                     const HostEvent& event,
                     v8::Local<v8::Value> (&arg_li)[2]) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  object
      ->Set(context, StringOf(isolate, "kind"),
            v8::Number::New(isolate, event.kind))
      .Check();
  object
      ->Set(context, StringOf(isolate, "id"),
            v8::Number::New(isolate, static_cast<double>(event.window_id)))
      .Check();
  object
      ->Set(context, StringOf(isolate, "generation"),
            v8::Number::New(isolate, event.generation))
      .Check();
  object
      ->Set(context, StringOf(isolate, "bounds"),
            BuiltinRectValue(isolate, context,
                             web0_pl_rect_t{event.state.bounds.x,
                                            event.state.bounds.y,
                                            event.state.bounds.width,
                                            event.state.bounds.height}))
      .Check();
  object->Set(context, StringOf(isolate, "show"),
              v8::Number::New(isolate, event.state.show))
      .Check();
  object->Set(context, StringOf(isolate, "on_top"),
              v8::Boolean::New(isolate, event.state.on_top != 0))
      .Check();
  object->Set(context, StringOf(isolate, "focused"),
              v8::Boolean::New(isolate, event.state.focused != 0))
      .Check();
  arg_li[0] = object;
  arg_li[1] = v8::Undefined(isolate);
  if (event.request == 0) {
    return 1;
  }
  v8::Local<v8::Function> prevent;
  if (!v8::Function::New(
           context, &BuiltinPreventClose,
           v8::External::New(isolate,
                             reinterpret_cast<void*>(event.request),
                             v8::kExternalPointerTypeTagDefault))
           .ToLocal(&prevent)) {
    return 1;
  }
  arg_li[1] = prevent;
  return 2;
}

PluginContext::PluginContext(v8::Isolate* isolate,
                             v8::Local<v8::Context> context,
                             const url::Origin& origin,
                             scoped_refptr<base::SequencedTaskRunner> runner,
                             CallerKind kind,
                             uint64_t token_hi,
                             uint64_t token_lo)
    : isolate_(isolate),
      context_(isolate, context),
      origin_(origin),
      runner_(runner),
      kind_(kind),
      token_hi_(token_hi),
      token_lo_(token_lo),
      handle_(isolate),
      buffer_(isolate),
      async_(std::move(runner),
             base::BindRepeating(&PluginContext::PollFuture,
                                 base::Unretained(this))),
      channel_(alive_) {
  env_.context = this;
  // The channel service runs the calls of the plugin on the sequence of this
  // context, and the wrappers of a type carry its methods (0308).
  channel_.set_run(base::BindRepeating(&PluginContext::RunChannel,
                                       base::Unretained(this)));
  handle_.set_method_callback(&PluginContext::MethodCallback);
  context->SetAlignedPointerInEmbedderDataV2(kPluginContextSlot, this,
                                             kPluginContextTag);
  // The windows of the plugin know the context from here on: who it is, and
  // where its events and their drops run (1302). The parameter went into
  // `async_` above and holds nothing now: the member is the sequence left.
  HostContext info;
  info.kind = kind;
  info.origin = origin.Serialize();
  info.token_hi = token_hi;
  info.token_lo = token_lo;
  info.runner = runner_;
  info.dispatch = this;
  info.deliver = &PluginContext::DeliverEvent;
  host_id_ = HostService::Get().RegisterContext(std::move(info));
  // A worker has no token of its own: the one window of its origin at the
  // moment it came up is the window it speaks for, and the grant stays what
  // it was. A window that goes away never hands it a capability (1603).
  if (kind_ == CallerKind::kWorker) {
    builtin_grant_ = GrantOfOrigin(origin_.Serialize()).value_or(0);
  }
  RegisterBuiltinWake(host_id_, this, alive_, runner_);
  // The plugin table only changes while no context is alive.
  PluginHost::ContextCreated();
}

PluginContext::~PluginContext() {
  // A context the weak callback of a worker closed is done already.
  Release();
  context_.Reset();
}

void PluginContext::ResetKeys() {
  for (auto& entry : key_li_) {
    entry.second.Reset();
  }
  key_li_.clear();
}

void PluginContext::Watch() {
  if (context_.IsEmpty() || !weak_anchor_.IsEmpty()) {
    return;
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  weak_anchor_.Reset(isolate_, context->Global());
  weak_anchor_.SetWeak(this, &PluginContext::OnWeak,
                       v8::WeakCallbackType::kParameter);
}

// static
void PluginContext::OnWeak(const v8::WeakCallbackInfo<PluginContext>& info) {
  PluginContext* self = info.GetParameter();
  // The first pass touches nothing of V8 but the handle it resets. The state of
  // the context goes in the second one, where no JavaScript runs: the worker
  // may be tearing down its isolate, so no API of it is called there.
  self->weak_anchor_.Reset();
  info.SetSecondPassCallback(&PluginContext::OnWeakCollected);
}

// static
void PluginContext::OnWeakCollected(
    const v8::WeakCallbackInfo<PluginContext>& info) {
  PluginContext* self = info.GetParameter();
  // The isolate is live in the second pass: it runs after the collection, on the
  // thread of the worker, and only JavaScript is out of reach there. So the state
  // of the context goes with the same calls as always, the accounting included.
  self->Close(info.GetIsolate());
  delete self;
}

bool PluginContext::AnyAllowed() const {
  for (const Plugin& plugin : PluginHost::Get().plugin_li()) {
    if (IsModuleAllowed(origin_, plugin.name)) {
      return true;
    }
  }
  return false;
}

bool PluginContext::AnyBuiltin() const {
  // A builtin is for a trusted source alone: a web window and a page that a
  // rule trusts for permissions are not the app.
  if (!IsTrustedOrigin(origin_)) {
    return false;
  }
  const uint32_t caller = CallerBitsOf(kind_);
  if (caller == 0) {
    return false;
  }
  for (const BuiltinModule& module : BuiltinModuleLi()) {
    if (!IsBuiltinAvailable(module, BuiltinPlatformOfBuild())) {
      continue;
    }
    for (const BuiltinExport& entry : module.export_li) {
      if ((entry.caller & caller) != 0) {
        return true;
      }
    }
  }
  return false;
}

uint32_t PluginContext::BuiltinGrant() const {
  switch (kind_) {
    case CallerKind::kHost:
      return AllCap();
    case CallerKind::kPage:
      // The UI thread published the grant under the token of the main frame;
      // a missing entry is no capability at all, never a default.
      return GrantOfToken(token_hi_, token_lo_).value_or(0);
    case CallerKind::kWorker: {
      // A worker has no token: the grant it resolved when the context came up
      // is the one it keeps, so a same-origin window that closes never hands
      // it the grant of another one.
      return builtin_grant_;
    }
  }
  return 0;
}

bool PluginContext::Install() {
  // `__web0Bind` is there where a module of the client belongs to the context,
  // and where the policy lets it import a plugin. Neither needs the other.
  // The receiver of the message channel is there where the grant of the
  // window carries `msg:host`, whether or not either of the two does (1303).
  if (context_.IsEmpty()) {
    return false;
  }
  const bool msg = (BuiltinGrant() & kCapMsgHost) == kCapMsgHost;
  if (!msg && !AnyAllowed() && !AnyBuiltin()) {
    return false;
  }
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  if (AnyAllowed() || AnyBuiltin()) {
    v8::Local<v8::Function> bind;
    if (!v8::Function::New(context, &PluginContext::BindCallback)
             .ToLocal(&bind)) {
      return false;
    }
    if (context->Global()
            ->DefineOwnProperty(context, StringOf(isolate_, "__web0Bind"), bind,
                                static_cast<v8::PropertyAttribute>(
                                    v8::ReadOnly | v8::DontEnum | v8::DontDelete))
            .IsNothing()) {
      return false;
    }
  }
  if (msg) {
    // The receiver of the messages of the startup script. The attributes are
    // the ones of `__web0Bind`: a page can call it, but it cannot take it
    // down, and it does not show in a walk of the global. A page that calls
    // it reaches the callbacks of its own subscriptions, which is no way to
    // a message of another window or of the startup script itself (1303).
    v8::Local<v8::Function> msg_fn;
    if (!v8::Function::New(context, &PluginContext::MsgCallback)
             .ToLocal(&msg_fn)) {
      return false;
    }
    if (context->Global()
            ->DefineOwnProperty(context, StringOf(isolate_, "__web0Msg"),
                                msg_fn,
                                static_cast<v8::PropertyAttribute>(
                                    v8::ReadOnly | v8::DontEnum | v8::DontDelete))
            .IsNothing()) {
      return false;
    }
  }
  return true;
}

void PluginContext::Release() {
  if (closed_) {
    return;
  }
  if (context_.IsEmpty()) {
    Close(isolate_);
    return;
  }
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  Close(isolate_);
  context_.Reset();
}

void PluginContext::Close(v8::Isolate* isolate) {
  if (closed_) {
    return;
  }
  closed_ = true;
  // The builtin calls and events go first, before the service drops them:
  // the flag stops a waker that runs after the context, and the promises and
  // the functions of the page are let go on this thread.
  alive_->store(false, std::memory_order_release);
  if (host_id_ != 0) {
    UnregisterBuiltinWake(host_id_);
  }
  for (auto& [token, call] : builtin_call_li_) {
    call.resolver.Reset();
  }
  builtin_call_li_.clear();
  for (BuiltinEvent* event : builtin_event_li_) {
    event->self = nullptr;
    event->fn.Reset();
  }
  builtin_event_li_.clear();
  // The subscriptions of the message channel go the same way, on this
  // thread: a message the startup script sent after this finds no callback
  // (1303). The messages of this context that wait in the service go with
  // the UnregisterContext below.
  for (BuiltinMsg* sub : msg_sub_li_) {
    sub->self = nullptr;
    sub->fn.Reset();
    delete sub;
  }
  msg_sub_li_.clear();
  // The calls of the windows and their subscriptions go first: the service
  // cancels every token and drops the callback data on this thread, where a
  // value of the plugin lives (1302).
  if (host_id_ != 0) {
    HostService::Get().UnregisterContext(host_id_);
    host_id_ = 0;
  }
  // The channels of the callbacks go before the futures: the calls that did not
  // run drop their descriptors on this thread, and the functions of the page are
  // let go here. A queued run that meets the close drops its descriptor once.
  channel_.Close(isolate);
  // The futures go next, before the state they may name: the drop of one frees
  // plugin state on this thread, and a queued poll of one sees the close and
  // touches nothing. Their promises settle no more.
  async_.Close();
  for (auto& entry : resolver_li_) {
    entry.second.Reset();
  }
  resolver_li_.clear();
  // The plugin's own state goes next, and it runs no call of the V8 API: the
  // release callback of a plugin only drops what it holds. A plugin that
  // prepared its state gets the callback whether or not it has a creation one.
  for (const Plugin* plugin : created_li_) {
    if (plugin->context_destroyed) {
      plugin->context_destroyed(&env_);
    }
  }
  created_li_.clear();
  prepared_li_.clear();
  failed_li_.clear();
  // Then the closures, the resources and the handles of values of JS (0304),
  // in that order.
  handle_.Close(isolate);
  // The allocations, the pins and the borrows of the bytes (0305): the stores go
  // with their pointers, and V8 frees the memory once no buffer holds it.
  buffer_.Close();
  module_li_.clear();
  ResetKeys();
  text_li_.clear();
  buf_li_.clear();
  weak_anchor_.Reset();
  env_.context = nullptr;
  // The embedder data of the context names this no more: a stale pointer there
  // would answer for a context that let its state go.
  if (isolate && !context_.IsEmpty()) {
    context_.Get(isolate)->SetAlignedPointerInEmbedderDataV2(
        kPluginContextSlot, nullptr, kPluginContextTag);
  }
  PluginHost::ContextDestroyed();
}

// static
void PluginContext::DeliverEvent(void* dispatch,
                                 const HostEventCallback& cb,
                                 const HostEvent& event) {
  auto* self = static_cast<PluginContext*>(dispatch);
  if (!self || self->is_closed() || !cb.call) {
    return;
  }
  v8::Isolate* isolate = self->isolate_;
  if (!isolate->IsCurrent()) {
    return;
  }
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = self->context_.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  // The callback of the plugin may throw: the exception is caught here and
  // logged, and no event task takes the context down with it.
  v8::TryCatch try_catch(isolate);
  if (cb.call == &PluginContext::BuiltinEventCall) {
    // The subscription of the page: the object it reads is made here, where
    // the title of a title event and the prevent of a close ask live
    // (1303). The raw event of the ABI carries neither.
    auto* entry = static_cast<BuiltinEvent*>(cb.data);
    if (!entry || entry->fn.IsEmpty()) {
      return;
    }
    // Two arguments, where the callback may keep the window: the object of
    // the event, and the function that prevents the ask of the close (1303).
    // Both are made here, where the scopes of the context are up.
    v8::Local<v8::Value> arg_li[2];
    const int argc = BuiltinEventArgs(isolate, context, event, arg_li);
    entry->fn.Get(isolate)
        ->Call(context, v8::Undefined(isolate), argc, arg_li)
        .IsEmpty();
    if (try_catch.HasCaught()) {
      LOG(WARNING) << "web0: the event callback of a page threw";
    }
    return;
  }
  web0_pl_event_t raw = {};
  raw.kind = event.kind;
  raw.window_id = event.window_id;
  raw.generation = event.generation;
  raw.state.bounds = {event.state.bounds.x, event.state.bounds.y,
                      event.state.bounds.width, event.state.bounds.height};
  raw.state.show = event.state.show;
  raw.state.on_top = event.state.on_top;
  raw.state.focused = event.state.focused;
  {
    // What the callback reads or borrows through the env goes back when it
    // ends, as after an entry: an event is a call of the plugin too.
    RetainFrame retain_frame(*self);
    cb.call(&self->env_, cb.data, &raw);
  }
  if (try_catch.HasCaught()) {
    LOG(WARNING) << "web0: the event callback of a plugin threw";
  }
}

bool PluginContext::Prepare(const Plugin& plugin, std::string_view name) {
  const std::string key(name);
  if (failed_li_.contains(key)) {
    Throw("the plugin did not take a context: " + key);
    return false;
  }
  if (prepared_li_.contains(key)) {
    return true;
  }
  if (plugin.context_created) {
    // The plugin may read or borrow through the env here: what it takes goes
    // back when the call ends.
    RetainFrame retain_frame(*this);
    if (plugin.context_created(&env_) != WEB0_PL_OK) {
      // A context that was not initialized is not imported: a call would reach
      // state the plugin never made.
      failed_li_.insert(key);
      Throw("the plugin did not take a context: " + key);
      return false;
    }
  }
  prepared_li_.insert(key);
  // A plugin that takes a context, or one that only has state to let go of,
  // hears the end of it.
  if (plugin.context_created || plugin.context_destroyed) {
    created_li_.push_back(&plugin);
  }
  return true;
}

v8::MaybeLocal<v8::Object> PluginContext::Bind(std::string_view name) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  const std::string key(name);
  auto at = module_li_.find(key);
  if (at != module_li_.end()) {
    return at->second.Get(isolate_);
  }
  // A module of the client comes before a plugin (1603), and a name that is
  // one is never a plugin whatever the table holds. `__web0Bind` is a global
  // of the page: it crops a builtin with the grant of the window, so calling
  // it directly reaches nothing the imported source left out.
  if (IsBuiltinName(name)) {
    const BuiltinModule* builtin = FindBuiltin(name);
    if (!builtin) {
      ThrowNamed("NotAllowed",
                 "no module of the client named " + key);
      return v8::MaybeLocal<v8::Object>();
    }
    if (!IsTrustedOrigin(origin_)) {
      ThrowNamed("NotAllowed",
                 origin_.Serialize() + " may not use " + key);
      return v8::MaybeLocal<v8::Object>();
    }
    v8::Local<v8::Object> object;
    if (!BindBuiltin(*builtin, BuiltinGrant()).ToLocal(&object)) {
      return v8::MaybeLocal<v8::Object>();
    }
    module_li_.emplace(key, v8::Global<v8::Object>(isolate_, object));
    return object;
  }
  const Plugin* plugin = PluginHost::Get().Find(name);
  if (!plugin) {
    Throw("no plugin is loaded as " + key);
    return v8::MaybeLocal<v8::Object>();
  }
  if (!IsModuleAllowed(origin_, name)) {
    Throw("NotAllowed: " + origin_.Serialize() + " may not import " + key);
    return v8::MaybeLocal<v8::Object>();
  }
  if (!Prepare(*plugin, name)) {
    return v8::MaybeLocal<v8::Object>();
  }
  v8::Local<v8::Object> object = v8::Object::New(isolate_);
  const auto attributes = static_cast<v8::PropertyAttribute>(
      v8::ReadOnly | v8::DontEnum | v8::DontDelete);
  for (const PluginFunction& fn : plugin->fn_li) {
    // The fast entry of 0307 rides on the same template: TurboFan calls it
    // where the call site is optimized, the callback everywhere else. A
    // function without one passes a null binding and behaves as before. V8
    // stops the process where a template that carries a fast entry may still
    // construct, so one that does refuses the construction.
    const bool fast = fn.fast_entry != nullptr;
    v8::Local<v8::FunctionTemplate> tpl = v8::FunctionTemplate::New(
        isolate_, &PluginContext::CallCallback,
        v8::External::New(isolate_, const_cast<PluginFunction*>(&fn),
                          v8::kExternalPointerTypeTagDefault),
        v8::Local<v8::Signature>(), 0,
        fast ? v8::ConstructorBehavior::kThrow : v8::ConstructorBehavior::kAllow,
        v8::SideEffectType::kHasSideEffect, fast ? &fn.c_fn : nullptr);
    v8::Local<v8::Function> function;
    if (!tpl->GetFunction(context).ToLocal(&function)) {
      Throw("no function for " + fn.name);
      return v8::MaybeLocal<v8::Object>();
    }
    if (object
            ->DefineOwnProperty(context, StringOf(isolate_, fn.name), function,
                                attributes)
            .IsNothing()) {
      Throw("no function for " + fn.name);
      return v8::MaybeLocal<v8::Object>();
    }
  }
  module_li_.emplace(key, v8::Global<v8::Object>(isolate_, object));
  return object;
}

v8::MaybeLocal<v8::Object> PluginContext::BindBuiltin(
    const BuiltinModule& module,
    uint32_t grant) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Object> object = v8::Object::New(isolate_);
  const auto attributes = static_cast<v8::PropertyAttribute>(
      v8::ReadOnly | v8::DontEnum | v8::DontDelete);
  const std::vector<const BuiltinExport*> export_li =
      CropBuiltin(module, CallerBitsOf(kind_), grant, BuiltinPlatformOfBuild());
  // A window module whose grant leaves no call is not there: the import
  // fails rather than a page calling a name that does nothing. The constants
  // and `cap` need no capability, so they are never in this count (1303).
  size_t call_count = 0;
  for (const BuiltinExport* entry : export_li) {
    if (entry->cap != 0) {
      ++call_count;
    }
  }
  if (module.id == BuiltinModuleId::kWindow && call_count == 0) {
    ThrowNamed("NotAllowed", origin_.Serialize() +
                                 " holds no capability of a window");
    return v8::MaybeLocal<v8::Object>();
  }
  for (const BuiltinExport* entry : export_li) {
    v8::Local<v8::Value> value;
    if (module.id == BuiltinModuleId::kWindow) {
      // A constant of the window module (1303), the frozen snapshot of the
      // capabilities of the platform, or a window function of the page that
      // starts a call of 1302 and answers a Promise of it.
      if (entry->cap == 0) {
        if (entry->name == "cap") {
          value = BuiltinPlatformCap(isolate_, context,
                                   HostService::Get().Capabilities());
        } else if (const BuiltinConstant* constant =
                       FindWindowConstant(entry->name)) {
          value = v8::Number::New(isolate_, constant->value);
        } else {
          Throw("NotAllowed: the module has no " + std::string(entry->name));
          return v8::MaybeLocal<v8::Object>();
        }
      } else {
        v8::Local<v8::Function> function;
        if (!v8::Function::New(
                 context, &PluginContext::BuiltinCall,
                 v8::External::New(isolate_, const_cast<BuiltinExport*>(entry),
                                   v8::kExternalPointerTypeTagDefault))
                 .ToLocal(&function)) {
          Throw("no function for " + std::string(entry->name));
          return v8::MaybeLocal<v8::Object>();
        }
        value = function;
      }
    } else {
      // A constant of the client: a string, or the frozen list of arguments.
      const std::string name(entry->name);
      if (name == "arg_li") {
        v8::Local<v8::Array> array = v8::Array::New(isolate_);
        const std::vector<std::string>& arg_li = GetConfig().arg_li;
        for (size_t at = 0; at < arg_li.size(); ++at) {
          v8::Local<v8::String> text;
          if (!Utf8(isolate_, arg_li[at]).ToLocal(&text)) {
            return v8::MaybeLocal<v8::Object>();
          }
          array->Set(context, static_cast<uint32_t>(at), text).Check();
        }
        array->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
        value = array;
      } else {
        std::string text;
        if (name == "name") {
          text = ClientName();
        } else if (name == "app_dir") {
          text = AppDir();
        } else if (name == "exe_dir") {
          text = ExeDir();
        } else if (name == "version") {
          text = ClientVersion();
        } else {
          Throw("NotAllowed: the page has no " + name);
          return v8::MaybeLocal<v8::Object>();
        }
        v8::Local<v8::String> string;
        if (!Utf8(isolate_, text).ToLocal(&string)) {
          return v8::MaybeLocal<v8::Object>();
        }
        value = string;
      }
    }
    if (object
            ->DefineOwnProperty(context, StringOf(isolate_, entry->name), value,
                                attributes)
            .IsNothing()) {
      Throw("no value for " + std::string(entry->name));
      return v8::MaybeLocal<v8::Object>();
    }
  }
  // The namespace of a module is read-only, and the object of `__web0Bind` is
  // the same: no page adds an export to it.
  if (object->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen)
          .IsNothing()) {
    return v8::MaybeLocal<v8::Object>();
  }
  return object;
}

void PluginContext::StartBuiltinCall(
    WindowOp op,
    BuiltinResult result,
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  // The waker names this context and the drain of its sequence: the UI thread
  // completes the slot, and the drain takes it with `call_take` (1603).
  web0_pl_call_t call = {};
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = sizeof(call);
  call.waker.ctx = host_id_;
  call.waker.wake = &PluginContext::WakeBuiltin;
  uint64_t token = 0;
  const web0_pl_status_t status =
      HostService::Get().StartOp(host_id_, std::move(op), &call, &token);
  if (status != WEB0_PL_OK) {
    const HostResult empty;
    SettleResolver(
        isolate_, context, resolver,
        NamedError(isolate_, context, BuiltinErrorName(status),
                   BuiltinErrorText(status, empty)),
        /*resolved=*/false, /*rethrow=*/false);
    info.GetReturnValue().Set(promise);
    return;
  }
  BuiltinCallEntry entry;
  entry.resolver.Reset(isolate_, resolver);
  entry.result = result;
  builtin_call_li_.emplace(token, std::move(entry));
  info.GetReturnValue().Set(promise);
}

void PluginContext::SettleBuiltinCall(BuiltinCallEntry& call,
                                      web0_pl_status_t status,
                                      const HostResult& result) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver = call.resolver.Get(isolate_);
  call.resolver.Reset();
  v8::Local<v8::Value> outcome;
  bool resolved = false;
  if (status == WEB0_PL_OK && result.status == WEB0_PL_OK) {
    switch (call.result) {
      case BuiltinResult::kBounds: {
        const HostRect& bounds = result.state.bounds;
        outcome = BuiltinRectValue(isolate_, context,
                            web0_pl_rect_t{bounds.x, bounds.y, bounds.width,
                                           bounds.height});
        break;
      }
      case BuiltinResult::kTitle:
        outcome = Utf8(isolate_, result.message).IsEmpty()
                      ? v8::Local<v8::Value>(v8::Undefined(isolate_))
                      : v8::Local<v8::Value>(
                            Utf8(isolate_, result.message).ToLocalChecked());
        break;
      case BuiltinResult::kVoid:
        outcome = v8::Undefined(isolate_);
        break;
      case BuiltinResult::kHandle:
        // The opaque handle of the window: its id is in the private slots of
        // the object, where the functions of the module read it and JS
        // cannot (1303).
        outcome = BuiltinWindowHandle(isolate_, context, result.window_id,
                                    result.generation);
        break;
    }
    resolved = true;
  } else {
    const web0_pl_status_t code =
        status == WEB0_PL_OK ? result.status : status;
    outcome = NamedError(isolate_, context, BuiltinErrorName(code),
                         BuiltinErrorText(code, result));
  }
  if (!SettleResolver(isolate_, context, resolver, outcome, resolved,
                      /*rethrow=*/false)) {
    LOG(WARNING) << "web0: the promise of a builtin call did not settle";
  }
}

void PluginContext::DrainBuiltinCalls() {
  if (closed_ || host_id_ == 0 || context_.IsEmpty()) {
    return;
  }
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  bool settled = false;
  for (auto it = builtin_call_li_.begin(); it != builtin_call_li_.end();) {
    HostResult result;
    const web0_pl_status_t status =
        HostService::Get().TakeCall(host_id_, it->first, &result);
    if (status == WEB0_PL_PENDING) {
      ++it;
      continue;
    }
    BuiltinCallEntry call = std::move(it->second);
    it = builtin_call_li_.erase(it);
    SettleBuiltinCall(call, status, result);
    settled = true;
  }
  // The promises settled with the drain: the microtasks of the page run here,
  // once no state of this context is used any more.
  if (settled) {
    v8::MicrotasksScope microtasks(context,
                                   v8::MicrotasksScope::kRunMicrotasks);
  }
}

// static
void PluginContext::WakeBuiltin(uint64_t id) {
  std::shared_ptr<BuiltinWake> wake;
  {
    base::AutoLock lock(WakeLock());
    const auto at = WakeLi().find(id);
    if (at == WakeLi().end()) {
      return;
    }
    wake = at->second;
  }
  const std::shared_ptr<std::atomic<bool>> alive = wake->alive.lock();
  if (!alive || !alive->load(std::memory_order_acquire) || !wake->runner) {
    return;
  }
  // One drain per wake: a hundred completions of the turn are one task.
  if (wake->posted.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  wake->runner->PostTask(FROM_HERE,
                         base::BindOnce(&PluginContext::DrainBuiltinTask,
                                        std::move(wake)));
}

// static
void PluginContext::DrainBuiltinTask(std::shared_ptr<BuiltinWake> wake) {
  // The flag goes before the drain: a completion that lands under it posts
  // the next task, and the call it completed is not lost.
  wake->posted.store(false, std::memory_order_release);
  const std::shared_ptr<std::atomic<bool>> alive = wake->alive.lock();
  if (!alive || !alive->load(std::memory_order_acquire) || !wake->context) {
    return;
  }
  wake->context->DrainBuiltinCalls();
}

void PluginContext::ForgetBuiltinEvent(BuiltinEvent* event) {
  builtin_event_li_.erase(event);
  event->self = nullptr;
  if (event->fn.IsEmpty()) {
    return;
  }
  if (!isolate_) {
    event->fn.Reset();
    return;
  }
  // The drop runs on the sequence of the context, where the isolate is alive;
  // the scopes make it current, as a task of the page would.
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  if (!context.IsEmpty()) {
    v8::Context::Scope context_scope(context);
  }
  event->fn.Reset();
}

// static
void PluginContext::DropBuiltinEvent(void* data) {
  auto* event = static_cast<BuiltinEvent*>(data);
  if (!event) {
    return;
  }
  if (event->self && event->alive && event->alive->load()) {
    event->self->ForgetBuiltinEvent(event);
  }
  delete event;
}

// static
void PluginContext::BuiltinEventCall(web0_pl_env_t /* env */,
                                     void* /* data */,
                                     const web0_pl_event_t* /* event */) {
  // The marker of a subscription of the page, never the entry: DeliverEvent
  // makes the object of the page, with the title of a title event and the
  // prevent of a close ask, where the scopes of the context are up (1303).
  NOTREACHED() << "the events of a page go through DeliverEvent";
}

void PluginContext::ForgetBuiltinMsg(BuiltinMsg* sub) {
  msg_sub_li_.erase(sub);
  sub->self = nullptr;
  if (sub->fn.IsEmpty()) {
    return;
  }
  if (!isolate_) {
    sub->fn.Reset();
    return;
  }
  // The drop runs on the thread of the context, where the isolate is alive,
  // as the drop of an event subscription does.
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  sub->fn.Reset();
}

// static
void PluginContext::MsgCallback(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  // The hidden receiver of the messages of the host channel (1303), on the
  // thread of the page. The client calls it with the channel and the bytes
  // of one message; a page may call it too, which reaches its own callbacks
  // and nothing else — the bytes carry no way to another window or to a
  // subscription of another context. What goes wrong on the way is dropped
  // with a note in the log, never thrown into the page.
  v8::Isolate* isolate = info.GetIsolate();
  v8::TryCatch try_catch(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    return;
  }
  if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsString()) {
    LOG(WARNING) << "web0: a message for a page is not a channel and bytes";
    return;
  }
  v8::String::Utf8Value channel(isolate, info[0]);
  v8::String::Utf8Value body(isolate, info[1]);
  if (!*channel) {
    return;
  }
  if (!*body) {
    LOG(WARNING) << "web0: a message for a page carries a body that is not "
                    "UTF-8";
    return;
  }
  // The bytes rode as a text of base64, since a script of JavaScript is the
  // only way into a page from the UI thread. An empty text is no bytes: the
  // call of `postHost` named no value at all.
  std::string bytes_text(*body, body.length());
  std::string decoded;
  if (!bytes_text.empty() && !base::Base64Decode(bytes_text, &decoded)) {
    LOG(WARNING) << "web0: a message for a page carries bytes that are not "
                 << "base64";
    return;
  }
  const std::vector<uint8_t> bytes(decoded.begin(), decoded.end());
  v8::Local<v8::Value> data;
  if (bytes.empty()) {
    data = v8::Undefined(isolate);
  } else if (!DeserializeMsgValue(isolate, context, bytes, &data)) {
    LOG(WARNING) << "web0: a message for a page carries bytes it cannot read";
    return;
  }
  self->DeliverBuiltinMsg(isolate, context,
                          std::string(*channel, channel.length()), data);
}

void PluginContext::DeliverBuiltinMsg(v8::Isolate* isolate,
                                      v8::Local<v8::Context> context,
                                      const std::string& channel,
                                      v8::Local<v8::Value> data) {
  // The callbacks run where the call of the receiver already is: the scope
  // of the context is up. A callback may stop a subscription of its own, so
  // the walk is over a snapshot, and one that went under an earlier callback
  // is skipped. Every callback has its own catch, so one that throws cannot
  // take the others down (1303).
  v8::Local<v8::Value> arg_li[2] = {StringOf(isolate, channel), data};
  const std::vector<BuiltinMsg*> walk_li(msg_sub_li_.begin(),
                                         msg_sub_li_.end());
  for (BuiltinMsg* sub : walk_li) {
    if (!msg_sub_li_.contains(sub) || sub->fn.IsEmpty() ||
        std::find(sub->channel_li.begin(), sub->channel_li.end(), channel) ==
            sub->channel_li.end()) {
      continue;
    }
    v8::TryCatch try_catch(isolate);
    sub->fn.Get(isolate)
        ->Call(context, v8::Undefined(isolate), 2, arg_li)
        .IsEmpty();
    if (try_catch.HasCaught()) {
      LOG(WARNING) << "web0: the message callback of a page threw";
    }
  }
}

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
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the plugin context is gone")));
    return;
  }
  auto* entry = static_cast<const BuiltinExport*>(
      info.Data().As<v8::External>()->Value(
          v8::kExternalPointerTypeTagDefault));
  if (!entry) {
    return;
  }
  const std::string_view name = entry->name;
  WindowOp op;
  BuiltinResult result = BuiltinResult::kVoid;
  if (name == "open") {
    std::string error;
    if (!OpenOptionsOf(isolate, context, info, self->BuiltinGrant(), &op,
                       &error)) {
      self->Refuse(error);
      return;
    }
    op.kind = WindowOpKind::kCreate;
    result = BuiltinResult::kHandle;
  } else if (name == "self") {
    op.kind = WindowOpKind::kBoundsGet;
    // `self` is the window of the caller itself: an argument it was given is
    // no window id. It answers the opaque handle of the window (1303).
    op.window_id = 0;
    result = BuiltinResult::kHandle;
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
    // (1303). A switch of the shape asks for `win:shape` next to the
    // `win:write` of the call, and a caller that lacks either loses the
    // whole call.
    if (info.Length() < 2 || !info[1]->IsObject()) {
      self->Refuse("set takes the window and an object of changes");
      return;
    }
    v8::Local<v8::Object> changes = info[1].As<v8::Object>();
    bool bounds_have = false;
    const auto side = [&](const char* key, int32_t* out) {
      v8::Local<v8::Value> number;
      if (!changes->Get(context, StringOf(isolate, key)).ToLocal(&number) ||
          number->IsUndefined() || number->IsNull()) {
        return true;
      }
      bounds_have = true;
      return number->Int32Value(context).To(out);
    };
    if (!side("x", &op.bounds.x) || !side("y", &op.bounds.y) ||
        !side("width", &op.bounds.width) ||
        !side("height", &op.bounds.height)) {
      self->Refuse("the bounds of set are numbers");
      return;
    }
    op.bounds_have = bounds_have;
    v8::Local<v8::Value> title;
    if (changes->Get(context, StringOf(isolate, "title")).ToLocal(&title) &&
        !title->IsUndefined() && !title->IsNull()) {
      if (!title->IsString()) {
        self->Refuse("the title of set is a string");
        return;
      }
      v8::String::Utf8Value text(isolate, title);
      if (!*text) {
        return;
      }
      op.title.assign(*text, text.length());
    }
    if (!BuiltinShapeOf(isolate, context, changes, &op.shape,
                        &op.shape_have)) {
      self->Refuse("the switches of set are booleans");
      return;
    }
    if (op.shape_have != 0 &&
        (self->BuiltinGrant() & kCapWinShape) != kCapWinShape) {
      self->ThrowNamed("NotAllowed",
                       "set with a switch of the shape wants win:shape");
      return;
    }
    op.kind = WindowOpKind::kSet;
    op.window_id = BuiltinWindowIdArg(context, info, 0);
  } else if (name == "cap") {
    // The capabilities of the platform, a synchronous snapshot of them
    // (1303). No window of the process is touched.
    info.GetReturnValue().Set(
        BuiltinPlatformCap(isolate, context,
                           HostService::Get().Capabilities()));
    return;
  } else if (name == "move") {
    int32_t x = 0;
    int32_t y = 0;
    if (!BuiltinIntArg(context, info, 0, &x) || !BuiltinIntArg(context, info, 1, &y)) {
      self->Refuse("move takes x and y");
      return;
    }
    op.kind = WindowOpKind::kMove;
    op.bounds.x = x;
    op.bounds.y = y;
    op.window_id = BuiltinWindowIdArg(context, info, 2);
  } else if (name == "boundsSet") {
    if (info.Length() < 1 || !info[0]->IsObject()) {
      self->Refuse("boundsSet takes a rectangle");
      return;
    }
    v8::Local<v8::Object> rect = info[0].As<v8::Object>();
    const auto number = [&](const char* key, int32_t* out) {
      v8::Local<v8::Value> value;
      return rect->Get(context, StringOf(isolate, key)).ToLocal(&value) &&
             value->Int32Value(context).To(out);
    };
    if (!number("x", &op.bounds.x) || !number("y", &op.bounds.y) ||
        !number("width", &op.bounds.width) ||
        !number("height", &op.bounds.height)) {
      self->Refuse("boundsSet wants x, y, width and height");
      return;
    }
    op.kind = WindowOpKind::kBoundsSet;
    op.window_id = BuiltinWindowIdArg(context, info, 1);
  } else if (name == "ignoreMouse") {
    if (!BuiltinBoolArg(info, 0, &op.ignore_mouse) ||
        !BuiltinBoolArg(info, 1, &op.forward_mouse)) {
      self->Refuse("ignoreMouse takes two booleans");
      return;
    }
    op.kind = WindowOpKind::kIgnoreMouse;
    op.window_id = BuiltinWindowIdArg(context, info, 2);
  } else if (name == "shapeSet") {
    if (info.Length() < 1 ||
        !BuiltinShapeOf(isolate, context, info[0], &op.shape, &op.shape_have)) {
      self->Refuse("shapeSet takes an object of switches");
      return;
    }
    op.kind = WindowOpKind::kShapeSet;
    op.window_id = BuiltinWindowIdArg(context, info, 1);
  } else if (name == "on") {
    uint32_t mask = 0;
    if (info.Length() < 2 || !info[1]->IsFunction() ||
        !BuiltinEventMaskOf(isolate, context, info[0], &mask)) {
      self->Refuse("on takes the kinds of events and a function");
      return;
    }
    const int64_t window_id = BuiltinWindowIdArg(context, info, 2);
    // A getter of an argument threw: the page sees its exception, and nothing
    // is subscribed.
    if (isolate->HasPendingException()) {
      return;
    }
    auto* event = new BuiltinEvent();
    event->self = self;
    event->alive = self->alive_;
    event->fn.Reset(isolate, info[1].As<v8::Function>());
    HostEventCallback callback;
    callback.data = event;
    callback.call = &PluginContext::BuiltinEventCall;
    callback.drop = &PluginContext::DropBuiltinEvent;
    uint64_t subscription = 0;
    const web0_pl_status_t status = HostService::Get().Subscribe(
        self->host_id_, window_id, mask, callback, &subscription);
    if (status != WEB0_PL_OK) {
      event->self = nullptr;
      event->fn.Reset();
      delete event;
      self->Throw(BuiltinErrorText(status, HostResult()));
      return;
    }
    self->builtin_event_li_.insert(event);
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(subscription)));
    return;
  } else if (name == "off") {
    // One `off` answers both kinds of subscription (1303): the ids of the
    // messages and the ids of the events draw from one space, so the id
    // names one of them and the other call is a no-op.
    uint64_t id = 0;
    if (info.Length() < 1 || !SafeSubscriptionId(isolate, info[0], &id)) {
      return;
    }
    for (BuiltinMsg* sub : self->msg_sub_li_) {
      if (sub->id == id) {
        self->ForgetBuiltinMsg(sub);
        delete sub;
        return;
      }
    }
    HostService::Get().Unsubscribe(self->host_id_, id);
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
    sub->alive = self->alive_;
    sub->id = HostService::AllocId();
    sub->channel_li = std::move(channel_li);
    sub->fn.Reset(isolate, info[1].As<v8::Function>());
    self->msg_sub_li_.insert(sub);
    info.GetReturnValue().Set(
        v8::Number::New(isolate, static_cast<double>(sub->id)));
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
    if (static_cast<size_t>(channel.length()) > kHostMessageByteMax) {
      self->ThrowNamed("RangeError",
                       "postHost takes a channel of at most " +
                           std::to_string(kHostMessageByteMax) + " bytes");
      return;
    }
    std::vector<uint8_t> bytes;
    if (info.Length() > 1 && !info[1]->IsUndefined() && !info[1]->IsNull()) {
      if (!SerializeMsgValue(isolate, context, info[1], &bytes)) {
        // The refusal of the clone left its TypeError: the page reads it.
        return;
      }
    }
    if (bytes.size() > kHostMessageByteMax) {
      self->ThrowNamed("RangeError",
                       "postHost takes a value of at most " +
                           std::to_string(kHostMessageByteMax) + " bytes");
      return;
    }
    HostService::Get().PostHostMessage(self->host_id_,
                                       std::string(*channel, channel.length()),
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
  self->StartBuiltinCall(std::move(op), result, info);
}

void PluginContext::Throw(std::string_view text) {
  isolate_->ThrowException(v8::Exception::Error(StringOf(isolate_, text)));
}

void PluginContext::ThrowType(std::string_view text) {
  isolate_->ThrowException(v8::Exception::TypeError(StringOf(isolate_, text)));
}

void PluginContext::Refuse(std::string_view text) {
  if (!isolate_->HasPendingException()) {
    ThrowType(text);
  }
}

void PluginContext::ThrowNamed(std::string_view name, std::string_view text) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  isolate_->ThrowException(NamedError(isolate_, context, name, text));
}

// static
void PluginContext::BindCallback(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the plugin context is gone")));
    return;
  }
  if (info.Length() < 1 || !info[0]->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "wants the name of a plugin")));
    return;
  }
  v8::String::Utf8Value name(isolate, info[0]);
  if (!*name) {
    return;
  }
  v8::Local<v8::Object> object;
  if (!self->Bind(std::string(*name, name.length())).ToLocal(&object)) {
    return;
  }
  info.GetReturnValue().Set(object);
}

// static
void PluginContext::CallCallback(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the plugin context is gone")));
    return;
  }
  auto* fn =
      static_cast<const PluginFunction*>(info.Data().As<v8::External>()->Value(
          v8::kExternalPointerTypeTagDefault));
  if (!fn) {
    return;
  }
  self->RunEntry(info, *fn, /*method=*/false);
}

// static
void PluginContext::MethodCallback(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the plugin context is gone")));
    return;
  }
  auto* fn =
      static_cast<const PluginFunction*>(info.Data().As<v8::External>()->Value(
          v8::kExternalPointerTypeTagDefault));
  if (!fn) {
    return;
  }
  self->RunEntry(info, *fn, /*method=*/true);
}

void PluginContext::RunEntry(
    const v8::FunctionCallbackInfo<v8::Value>& info,
    const PluginFunction& fn,
    bool method) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  // A method names its receiver in arg 0: a descriptor without one is no
  // method of the host, and no slot of a call.
  if (method && fn.arg_tag_li.empty()) {
    Throw("the method has no receiver");
    return;
  }
  // A call may leave arguments out and pass more: the slots the descriptor
  // declares take the values of the call, an argument left out stays NONE,
  // and the ones beyond the descriptor cross as values the entry may read. A
  // method names its receiver in arg 0, `info.This()`, and the declared
  // arguments after it.
  const uint32_t declared =
      static_cast<uint32_t>(fn.arg_tag_li.size()) - (method ? 1 : 0);
  const auto given = static_cast<uint32_t>(info.Length());
  const uint32_t argc = method ? given + 1 : given;
  // The bytes of the slots of this call: a host call the entry makes adds to
  // them, and they live until the call is over. A nested call only releases
  // what it added.
  RetainFrame retain_frame(*this);
  std::vector<web0_pl_slot_t> slot_li(
      std::max(declared + (method ? 1 : 0), argc));
  web0_pl_slot_t ret = {};
  web0_pl_status_t status = WEB0_PL_OK;
  std::string type_error;
  {
    // The conversions and the call may throw. The exception is held by this
    // TryCatch; it is re-thrown after the scope, so the host's own Throw is
    // not swallowed by it.
    v8::TryCatch try_catch(isolate);
    bool converted = true;
    if (method &&
        !SlotFromValue(&env_, info.This(), fn.arg_tag_li[0],
                       Place::Argument(fn, 0), &slot_li[0])) {
      converted = false;
    }
    for (uint32_t at = 0; converted && at < std::min(declared, given); ++at) {
      const uint32_t slot_at = method ? at + 1 : at;
      if (!SlotFromValue(&env_, info[at], fn.arg_tag_li[slot_at],
                         Place::Argument(fn, slot_at), &slot_li[slot_at])) {
        converted = false;
        break;
      }
    }
    for (uint32_t at = declared; converted && at < given; ++at) {
      const uint32_t slot_at = method ? at + 1 : at;
      slot_li[slot_at].tag = WEB0_PL_TAG_VALUE;
      slot_li[slot_at].u.val = ValueWord(info[at]);
    }
    if (!converted) {
      if (try_catch.HasCaught()) {
        try_catch.ReThrow();
        return;
      }
      type_error = "an argument has the wrong type";
    } else {
      v8::MicrotasksScope microtasks(context,
                                     v8::MicrotasksScope::kDoNotRunMicrotasks);
      status = fn.entry(&env_, slot_li.empty() ? nullptr : slot_li.data(), argc,
                        &ret);
      if (try_catch.HasCaught()) {
        try_catch.ReThrow();
        return;
      }
    }
  }
  if (!type_error.empty()) {
    ThrowType(type_error);
    return;
  }
  if (status == WEB0_PL_THROW) {
    Throw("the plugin threw");
    return;
  }
  if (status == WEB0_PL_ERR_CLOSED) {
    ThrowType("the resource is closed");
    return;
  }
  if (status == WEB0_PL_ERR_BORROW) {
    ThrowType("the resource is borrowed");
    return;
  }
  if (status == WEB0_PL_ERR_ABI) {
    Throw("the plugin and this client do not share an ABI");
    return;
  }
  if (status == WEB0_PL_ERR_ARG) {
    ThrowType("the plugin was given an argument it does not take");
    return;
  }
  if (status != WEB0_PL_OK) {
    Throw("the plugin failed: " + std::to_string(status));
    return;
  }
  // The async function of the plugin: the promise is made here, and the first
  // poll settles it or leaves it pending (0306).
  if (fn.ret_tag == WEB0_PL_TAG_FUTURE) {
    if (ret.tag != WEB0_PL_TAG_FUTURE || !ret.u.fut) {
      Throw("the plugin returned no future to poll");
      return;
    }
    v8::Local<v8::Value> promise;
    if (!CallFuture(ret.u.fut).ToLocal(&promise)) {
      return;
    }
    info.GetReturnValue().Set(promise);
    return;
  }
  // A function that answers nothing, and the None of an Option, cross as an
  // empty slot whatever the declared tag is.
  if (ret.tag != WEB0_PL_TAG_NONE && ret.tag != fn.ret_tag) {
    Throw("the plugin returned a value of another type");
    return;
  }
  v8::Local<v8::Value> value;
  if (!ValueFromSlot(&env_, ret).ToLocal(&value)) {
    Throw("the plugin returned a value this card does not take");
    return;
  }
  info.GetReturnValue().Set(value);
}

void PluginContext::RunChannel(ChannelEntry& entry, ChannelTask& task) {
  if (closed_ || !isolate_->IsCurrent()) {
    task.Cancel();
    return;
  }
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  if (context.IsEmpty()) {
    task.Cancel();
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Function> fn = entry.fn.Get(isolate_);
  if (fn.IsEmpty()) {
    task.Cancel();
    return;
  }
  // The bytes and the borrows of the call go with it, as the ones of an entry
  // do: the plugin may pass a string, a buffer or a resource to the function.
  RetainFrame retain_frame(*this);
  // The call runs arbitrary JavaScript, which may reenter the plugin and close
  // the context: what it throws is caught here and logged, as the event of a
  // subscription has it, and nothing of this context is touched afterwards.
  v8::TryCatch try_catch(isolate_);
  {
    v8::MicrotasksScope microtasks(context,
                                   v8::MicrotasksScope::kDoNotRunMicrotasks);
    task.Run(&env_, ValueWord(fn));
  }
  if (try_catch.HasCaught()) {
    LOG(WARNING) << "web0: a channel call of a plugin threw";
  }
}

v8::MaybeLocal<v8::Value> PluginContext::CallFuture(web0_pl_future_t* future) {
  if (!future) {
    Throw("the plugin returned no future");
    return v8::MaybeLocal<v8::Value>();
  }
  // A future of another ABI, and one without a poll or a drop, stays with the
  // plugin: the host takes none it cannot poll, and none it cannot free.
  if (WEB0_PL_ABI_MAJOR(future->abi_version) !=
          WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      future->struct_size < WEB0_PL_FIELD_END(web0_pl_future_t, drop) ||
      !future->poll || !future->drop) {
    Throw("the plugin returned a future this client does not take");
    return v8::MaybeLocal<v8::Value>();
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    // The host took the future at the boundary: the allocation frees even
    // where V8 makes no promise.
    future->drop(future->data);
    return v8::MaybeLocal<v8::Value>();
  }
  // The table keeps the future while it is pending, and the promise with it: a
  // page that dropped the promise still gets its task settled.
  const uint64_t id = async_.Add(*future);
  if (id == 0) {
    future->drop(future->data);
    Throw("the plugin context is closed");
    return v8::MaybeLocal<v8::Value>();
  }
  resolver_li_[id].Reset(isolate_, resolver);
  switch (PollOnce(id, *future, /*rethrow=*/true)) {
    case PollResult::kPending:
      // The future would never be polled again: the promise fails now instead
      // of waiting for a task no thread will post.
      if (!async_.has_runner() &&
          !RejectFuture(id, "the context has no task runner", true)) {
        return v8::MaybeLocal<v8::Value>();
      }
      return resolver->GetPromise();
    case PollResult::kSettled:
      return resolver->GetPromise();
    case PollResult::kSettleFailed:
      // The refusal of V8 is the exception of the call.
      return v8::MaybeLocal<v8::Value>();
  }
  return v8::MaybeLocal<v8::Value>();
}

PluginContext::PollResult PluginContext::PollOnce(uint64_t id,
                                                  web0_pl_future_t& future,
                                                  bool rethrow) {
  // The bytes of the slots the poll reads live until it ends.
  RetainFrame retain_frame(*this);
  const web0_pl_waker_t waker = {id, &WakeWaker};
  web0_pl_slot_t ret = {};
  web0_pl_status_t status = WEB0_PL_OK;
  v8::Local<v8::Value> thrown;
  {
    // The exception of a poll is the rejection of the promise, not one of the
    // call: this TryCatch holds it, and the plugin settles nothing on its own.
    v8::TryCatch try_catch(isolate_);
    {
      v8::MicrotasksScope microtasks(context_.Get(isolate_),
                                     v8::MicrotasksScope::kDoNotRunMicrotasks);
      status = future.poll(&env_, future.data, waker, &ret);
    }
    if (try_catch.HasCaught()) {
      thrown = try_catch.Exception();
    }
  }
  // A PENDING with an exception is no pending future: the promise rejects, and
  // the settle is the outcome of this poll.
  if (thrown.IsEmpty() && status == WEB0_PL_PENDING) {
    return PollResult::kPending;
  }
  return SettleFuture(id, status, ret, thrown, rethrow)
             ? PollResult::kSettled
             : PollResult::kSettleFailed;
}

void PluginContext::PollFuture(FutureEntry& entry) {
  if (closed_ || entry.closed.load(std::memory_order_acquire)) {
    return;
  }
  v8::Isolate* isolate = isolate_;
  DCHECK(isolate->IsCurrent());
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = context_.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  const PollResult result =
      PollOnce(entry.id, entry.future, /*rethrow=*/false);
  if (result == PollResult::kPending) {
    return;
  }
  // The settle V8 refused left its exception in the catch of the settle, and no
  // promise to run a microtask for.
  if (result == PollResult::kSettleFailed) {
    return;
  }
  // The promise settled and the future went with it. The microtasks of the
  // settle run here, after every use of this context: a reentry may close it,
  // and nothing of it is touched past the checkpoint.
  v8::MicrotasksScope microtasks(context, v8::MicrotasksScope::kRunMicrotasks);
}

bool PluginContext::SettleFuture(uint64_t id,
                                 web0_pl_status_t status,
                                 const web0_pl_slot_t& ret,
                                 v8::Local<v8::Value> thrown,
                                 bool rethrow) {
  const auto at = resolver_li_.find(id);
  if (at == resolver_li_.end()) {
    return true;
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  v8::Local<v8::Value> outcome;
  bool resolved = false;
  if (!thrown.IsEmpty()) {
    outcome = thrown;
  } else if (status == WEB0_PL_OK) {
    if (ValueFromSlot(&env_, ret).ToLocal(&outcome)) {
      resolved = true;
    } else {
      outcome = v8::Exception::Error(StringOf(
          isolate_, "the plugin returned a value this card does not take"));
    }
  } else {
    outcome = v8::Exception::Error(StringOf(isolate_, StatusText(status)));
  }
  const bool settled =
      SettleResolver(isolate_, context, resolver, outcome, resolved, rethrow);
  at->second.Reset();
  resolver_li_.erase(at);
  // The promise is settled: the plugin frees its allocation, once, and the
  // waker of the future names nothing from now on.
  async_.Settle(id);
  if (!settled) {
    LOG(WARNING) << "web0: the promise of a plugin future did not settle";
  }
  return settled;
}

bool PluginContext::RejectFuture(uint64_t id,
                                 std::string_view text,
                                 bool rethrow) {
  const auto at = resolver_li_.find(id);
  if (at == resolver_li_.end()) {
    return true;
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  const bool settled = SettleResolver(
      isolate_, context, resolver,
      v8::Exception::Error(StringOf(isolate_, text)), /*resolved=*/false,
      rethrow);
  at->second.Reset();
  resolver_li_.erase(at);
  async_.Settle(id);
  if (!settled) {
    LOG(WARNING) << "web0: the promise of a plugin future did not settle";
  }
  return settled;
}

}  // namespace web0
