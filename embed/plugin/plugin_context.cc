#include "web0/plugin/plugin_context.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/task/sequenced_task_runner.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-value-serializer.h"
#include "web0/client/plugin_platform.h"
#include "web0/platform/native_window.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/host_channel.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"
#include "web0/plugin/window_shape.h"

namespace web0 {

namespace {

// The platform of the process, where `Platform()` reads it: the client's own,
// or the one of a test of the plugin layer. It is set before the first context
// and lives as long as the process.
const PluginPlatform* g_platform = nullptr;

}  // namespace

const PluginPlatform& Platform() {
  return *g_platform;
}

void SetPlatformForTest(const PluginPlatform* platform) {
  g_platform = platform;
}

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

void RegisterBuiltinWake(uint64_t id,
                         PluginContext* context,
                         std::shared_ptr<std::atomic<bool>> alive,
                         scoped_refptr<base::SequencedTaskRunner> runner) {
  auto wake = std::make_shared<ContextWake>();
  wake->context = context;
  wake->alive = std::move(alive);
  wake->runner = std::move(runner);
  WakeTable<ContextWakeRef>::Get().Register(id, std::move(wake));
}

void UnregisterBuiltinWake(uint64_t id) {
  // A drain already posted holds its own reference to the entry, and meets a
  // context that closed.
  ContextWakeRef wake;
  WakeTable<ContextWakeRef>::Get().Take(id, &wake);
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

// The wake the host hands a plugin: an id of the process, and the post of one
// poll on the sequence of its context (0306). It runs on whatever thread the
// plugin woke from.
void WakeWaker(uint64_t ctx) {
  AsyncTable::Wake(ctx);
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
      ThrowError(isolate, "the promise did not settle");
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
    ThrowType(isolate, v8::Local<v8::String>(message));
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

// The window a handle names: the id of the private slot of the handle. 0
// where the value is no handle: a bare number and an object of another shape
// name no window (1303).
int64_t BuiltinWindowIdOf(v8::Local<v8::Context> context,
                          v8::Local<v8::Value> value) {
  if (!value->IsObject()) {
    return 0;
  }
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Private> id_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinIdSlot));
  v8::Local<v8::Value> id;
  if (!value.As<v8::Object>()->GetPrivate(context, id_key).ToLocal(&id) ||
      !id->IsNumber()) {
    return 0;
  }
  int64_t number = 0;
  return id->IntegerValue(context).To(&number) ? number : 0;
}

v8::Local<v8::Value> BuiltinPlatformCap(v8::Isolate* isolate,
                                      v8::Local<v8::Context> context,
                                      uint32_t bits) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  for (const PlatformCap& cap : PlatformCapLi()) {
    object->Set(context, StringOf(isolate, cap.name),
                v8::Boolean::New(isolate, (bits & cap.bit) != 0))
        .Check();
  }
  object->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return object;
}

// The shape bits `shapeSet` names: every key written is a bit of the shape,
// and a bit of `shape_have`, so a switch left out stays what it was.
// `skip_taskbar` is no shape bit of the ABI: it is a switch of `open` alone,
// and the shape of a window that is already there does not carry it (1303).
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
  for (const ShapeKey& key : ShapeKeyLi()) {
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
  return !ShapeDecorationContradicts(*shape, *shape_have);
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
  const uint64_t number = reinterpret_cast<uint64_t>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
  if (number != 0) {
    HostService::Get().PreventClose(IdOf(IdKind::kAsk, number));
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
    const uint32_t bit = EventMaskOfName(name_text);
    if (bit == 0) {
      return false;
    }
    bits |= bit;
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
                             reinterpret_cast<void*>(IdNumber(event.request)),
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
      record_(std::make_shared<ContextRecord>()),
      handle_(isolate),
      buffer_(isolate),
      async_(runner,
             base::BindRepeating(&PluginContext::PollFuture,
                                 base::Unretained(this))),
      channel_(record_->sink.alive) {
  env_.context = this;
  // The keys of the fixed fields of `open` are here before the first call of
  // the page, so reading the options of a window allocates no string (2302).
  WindowKeyInit(this);
  // The channel service runs the calls of the plugin on the sequence of this
  // context, and the wrappers of a type carry its methods (0308).
  channel_.set_run(base::BindRepeating(&PluginContext::RunChannel,
                                       base::Unretained(this)));
  handle_.set_method_callback(&PluginContext::MethodCallback);
  context->SetAlignedPointerInEmbedderDataV2(kPluginContextSlot, this,
                                             kPluginContextTag);
  // The windows of the plugin know the context from here on: who it is, and
  // where its events and their drops run (1302).
  record_->kind = kind;
  record_->origin = origin.Serialize();
  record_->token_hi = token_hi;
  record_->token_lo = token_lo;
  record_->sink.runner = std::move(runner);
  record_->sink.dispatch = this;
  record_->sink.deliver = &PluginContext::DeliverEvent;
  // The startup script is the one receiver of the host channel (1303): the
  // service hands its messages here, on this sequence.
  if (kind == CallerKind::kHost) {
    record_->msg_deliver = &PluginContext::BuiltinMsgDeliver;
  }
  const uint64_t host_id =
      HostService::Get().RegisterContext(std::move(*record_));
  // The record the service registered is the one this context keeps: the
  // registration put the id in it, and the plugin side reads every field from
  // the same place from here on.
  record_ = HostService::Get().RecordOf(host_id);
  // A worker has no token of its own: the one window of its origin at the
  // moment it came up is the window it speaks for, and the grant stays what
  // it was. A window that goes away never hands it a capability (1603).
  if (record_->kind == CallerKind::kWorker) {
    builtin_grant_ = GrantOfOrigin(origin_.Serialize()).value_or(0);
  }
  RegisterBuiltinWake(record_->id, this, record_->sink.alive,
                      record_->sink.runner);
  // The plugin table only changes while no renderer context is alive. The
  // context of the startup script counts for nothing here: it exists as long
  // as the runtime, and `loadPlugin` grows the table until a plugin module
  // binds (1609, 1703).
  if (record_->kind != CallerKind::kHost) {
    PluginHost::ContextCreated();
  }
}

PluginContext::~PluginContext() {
  // A context the weak callback of a worker closed is done already.
  Release();
  context_.Reset();
}

void PluginContext::ResetKeys() {
  for (v8::Global<v8::String>& key : key_li_) {
    key.Reset();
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
  const std::string origin = origin_.Serialize();
  for (const Plugin& plugin : PluginHost::Get().plugin_li()) {
    if (Platform().IsModuleAllowed(origin, plugin.name)) {
      return true;
    }
  }
  return false;
}

bool PluginContext::AnyBuiltin() const {
  // A builtin is for a trusted source alone: a web window and a page that a
  // rule trusts for permissions are not the app.
  if (!Platform().IsTrustedOrigin(origin_.Serialize())) {
    return false;
  }
  const uint32_t caller = CallerBitsOf(record_->kind);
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
  switch (record_->kind) {
    case CallerKind::kHost:
      return Platform().AllCap();
    case CallerKind::kPage:
      // The UI thread published the grant under the token of the main frame;
      // a missing entry is no capability at all, never a default.
      return GrantOfToken(record_->token_hi, record_->token_lo).value_or(0);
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
  static const std::optional<CapSet> msg_host = CapOfName("msg:host");
  const bool msg = msg_host && HasCap(BuiltinGrant(), *msg_host);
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
  if (record_->closed) {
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
  if (record_->closed) {
    return;
  }
  record_->closed = true;
  // The builtin calls and events go first, before the service drops them:
  // the flag stops a waker that runs after the context, and the promises and
  // the functions of the page are let go on this thread.
  record_->sink.alive->store(false, std::memory_order_release);
  if (record_->id != 0) {
    UnregisterBuiltinWake(record_->id);
  }
  for (auto& [token, call] : builtin_call_li_) {
    call.resolver.Reset();
  }
  builtin_call_li_.clear();
  for (BuiltinEvent* event : builtin_event_li_) {
    event->fn.Reset();
  }
  builtin_event_li_.clear();
  // The subscriptions of the message channel go the same way, on this
  // thread: a message the startup script sent after this finds no callback
  // (1303). The messages of this context that wait in the service go with
  // the UnregisterContext below.
  for (BuiltinMsg* sub : msg_sub_li_) {
    sub->fn.Reset();
    delete sub;
  }
  msg_sub_li_.clear();
  // The calls of the windows and their subscriptions go first: the service
  // cancels every token and drops the callback data on this thread, where a
  // value of the plugin lives (1302).
  if (record_->id != 0) {
    HostService::Get().UnregisterContext(record_->id);
    record_->id = 0;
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
  text_.Clear();
  buf_li_.clear();
  weak_anchor_.Reset();
  env_.context = nullptr;
  // The embedder data of the context names this no more: a stale pointer there
  // would answer for a context that let its state go.
  if (isolate && !context_.IsEmpty()) {
    context_.Get(isolate)->SetAlignedPointerInEmbedderDataV2(
        kPluginContextSlot, nullptr, kPluginContextTag);
  }
  if (record_->kind != CallerKind::kHost) {
    PluginHost::ContextDestroyed();
  }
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
  v8::Isolate::Scope isolate_scope(isolate);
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
    if (!Platform().IsTrustedOrigin(origin_.Serialize())) {
      ThrowNamed("NotAllowed",
                 origin_.Serialize() + " may not use " + key);
      return v8::MaybeLocal<v8::Object>();
    }
    v8::Local<v8::Object> object;
    if (!BindBuiltin(*builtin).ToLocal(&object)) {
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
  // The policy of the pages has no say over the startup script: which plugins
  // its modules import is the `loadPlugin` of the script itself (1609), and
  // the loader of its modules checks that before it binds.
  if (record_->kind != CallerKind::kHost &&
      !Platform().IsModuleAllowed(origin_.Serialize(), name)) {
    Throw("NotAllowed: " + origin_.Serialize() + " may not import " + key);
    return v8::MaybeLocal<v8::Object>();
  }
  if (!Prepare(*plugin, name)) {
    return v8::MaybeLocal<v8::Object>();
  }
  bound_module_ = true;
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

const std::vector<const BuiltinExport*>& PluginContext::ExportsOf(
    const BuiltinModule& module) {
  std::optional<std::vector<const BuiltinExport*>>& kept =
      export_li_[static_cast<size_t>(module.id)];
  if (!kept) {
    kept = CropBuiltin(module, CallerBitsOf(record_->kind), BuiltinGrant(),
                       BuiltinPlatformOfBuild());
  }
  return *kept;
}

v8::MaybeLocal<v8::Object> PluginContext::BindBuiltin(
    const BuiltinModule& module) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Object> object = v8::Object::New(isolate_);
  const auto attributes = static_cast<v8::PropertyAttribute>(
      v8::ReadOnly | v8::DontEnum | v8::DontDelete);
  const std::vector<const BuiltinExport*>& export_li = ExportsOf(module);
  // A window module whose grant leaves no call is not there: the import
  // fails rather than a page calling a name that does nothing. The constants
  // and `cap` need no capability, so they are never in this count (1303).
  size_t call_count = 0;
  for (const BuiltinExport* entry : export_li) {
    if (entry->CapBit() != 0) {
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
      if (entry->CapBit() == 0) {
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
        const std::vector<std::string> arg_li = Platform().ArgLi();
        for (size_t at = 0; at < arg_li.size(); ++at) {
          array
              ->Set(context, static_cast<uint32_t>(at),
                    StringOf(isolate_, arg_li[at]))
              .Check();
        }
        array->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
        value = array;
      } else {
        std::string text;
        if (name == "name") {
          text = Platform().Name();
        } else if (name == "app_dir") {
          text = Platform().AppDir();
        } else if (name == "exe_dir") {
          text = Platform().ExeDir();
        } else if (name == "version") {
          text = Platform().Version();
        } else {
          Throw("NotAllowed: the page has no " + name);
          return v8::MaybeLocal<v8::Object>();
        }
        value = StringOf(isolate_, text);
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
  call.waker.ctx = record_->id;
  call.waker.wake = &PluginContext::WakeBuiltin;
  uint64_t token = 0;
  const web0_pl_status_t status =
      HostService::Get().StartOp(record_->id, std::move(op), &call, &token);
  if (status != WEB0_PL_OK) {
    SettleResolver(isolate_, context, resolver,
                   StatusError(isolate_, context, status),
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
        outcome = StringOf(isolate_, result.message);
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
    outcome = StatusError(isolate_, context, code, result.message,
                          result.window_id);
  }
  if (!SettleResolver(isolate_, context, resolver, outcome, resolved,
                      /*rethrow=*/false)) {
    LOG(WARNING) << "web0: the promise of a builtin call did not settle";
  }
}

void PluginContext::DrainBuiltinCalls() {
  if (record_->closed || record_->id == 0 || context_.IsEmpty()) {
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  // The calls the service took, out of the map before a promise settles: a
  // settle runs the microtasks of the page, and a call they start inserts
  // another entry into the map.
  struct Taken {
    uint64_t token;
    BuiltinCallEntry call;
    HostResult result;
    web0_pl_status_t status;
  };
  std::vector<Taken> taken_li;
  for (auto& [token, call] : builtin_call_li_) {
    HostResult result;
    const web0_pl_status_t status =
        HostService::Get().TakeCall(record_->id, token, &result);
    if (status == WEB0_PL_PENDING) {
      continue;
    }
    taken_li.push_back(Taken{token, std::move(call), result, status});
  }
  bool settled = false;
  for (Taken& taken : taken_li) {
    builtin_call_li_.erase(taken.token);
  }
  for (Taken& taken : taken_li) {
    SettleBuiltinCall(taken.call, taken.status, taken.result);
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
  WakeTable<ContextWakeRef>::Get().Wake(id, [](ContextWakeRef& wake) {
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
                                          wake));
  });
}

// static
void PluginContext::DrainBuiltinTask(ContextWakeRef wake) {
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
  HostMessage message;
  std::vector<uint8_t> bytes;
  if (!DecodeHostMessage(std::string_view(*channel, channel.length()),
                         std::string_view(*body, body.length()),
                         &message.channel, &bytes)) {
    LOG(WARNING) << "web0: a message for a page carries bytes that are not "
                 << "base64";
    return;
  }
  v8::Local<v8::Value> data;
  if (bytes.empty()) {
    data = v8::Undefined(isolate);
  } else if (!DeserializeMsgValue(isolate, context, bytes, &data)) {
    LOG(WARNING) << "web0: a message for a page carries bytes it cannot read";
    return;
  }
  self->DeliverBuiltinMsg(isolate, context, message, data);
}

// static
void PluginContext::BuiltinMsgDeliver(void* dispatch,
                                      const HostMessage& message) {
  auto* self = static_cast<PluginContext*>(dispatch);
  if (!self || self->is_closed()) {
    return;
  }
  v8::Isolate* isolate = self->isolate_;
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = self->context_.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Value> data;
  if (message.bytes.empty()) {
    // The page sent no value: the callback reads undefined.
    data = v8::Undefined(isolate);
  } else if (!DeserializeMsgValue(isolate, context, message.bytes, &data)) {
    LOG(WARNING) << "web0: a message of the host channel carries bytes it "
                    "cannot read";
    return;
  }
  self->DeliverBuiltinMsg(isolate, context, message, data);
}

void PluginContext::DeliverBuiltinMsg(v8::Isolate* isolate,
                                      v8::Local<v8::Context> context,
                                      const HostMessage& message,
                                      v8::Local<v8::Value> data) {
  // The callbacks run where the call of the receiver already is: the scope
  // of the context is up. A page hears the channel and the value; the startup
  // script hears the handle of the window that sent and the value (1303). A
  // callback may stop a subscription of its own, so the walk is over a
  // snapshot, and one that went under an earlier callback is skipped. Every
  // callback has its own catch, so one that throws cannot take the others
  // down.
  v8::Local<v8::Value> arg_li[2];
  if (record_->kind == CallerKind::kHost) {
    arg_li[0] = BuiltinWindowHandle(isolate, context, message.window_id,
                                   message.generation);
  } else {
    arg_li[0] = StringOf(isolate, message.channel);
  }
  arg_li[1] = data;
  const std::vector<BuiltinMsg*> walk_li(msg_sub_li_.begin(),
                                         msg_sub_li_.end());
  for (BuiltinMsg* sub : walk_li) {
    if (!msg_sub_li_.contains(sub) || sub->fn.IsEmpty() ||
        std::find(sub->channel_li.begin(), sub->channel_li.end(),
                  message.channel) == sub->channel_li.end()) {
      continue;
    }
    v8::TryCatch try_catch(isolate);
    sub->fn.Get(isolate)
        ->Call(context, v8::Undefined(isolate), 2, arg_li)
        .IsEmpty();
    if (try_catch.HasCaught()) {
      LOG(WARNING) << "web0: the message callback of a context threw";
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

void PluginContext::Throw(std::string_view text) {
  ThrowError(isolate_, text);
}

void PluginContext::Refuse(std::string_view text) {
  RefuseIfNoPending(isolate_, text);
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
    ThrowError(isolate, "the plugin context is gone");
    return;
  }
  if (info.Length() < 1 || !info[0]->IsString()) {
    ThrowType(isolate, "wants the name of a plugin");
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
    ThrowError(isolate, "the plugin context is gone");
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
    ThrowError(isolate, "the plugin context is gone");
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
    ThrowType(isolate, type_error);
    return;
  }
  if (ThrowStatus(isolate, status, "the resource is closed")) {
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
  if (record_->closed) {
    task.Cancel();
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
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
  // A future without a poll or a drop, and one of another ABI, stays with the
  // plugin: the host takes none it cannot poll, and none it cannot free.
  if (!Exact(*future) || !future->poll || !future->drop) {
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
  if (record_->closed || entry.closed.load(std::memory_order_acquire)) {
    return;
  }
  v8::Isolate* isolate = isolate_;
  // The task runs on the sequence of the context, which is the host thread
  // for the startup script: the isolate is current there only while a scope
  // of it is up (1609).
  v8::Isolate::Scope isolate_scope(isolate);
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
  const v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  // The entry goes before the promise settles: a settle runs the microtasks of
  // the page, and a call they start inserts another resolver into this table.
  at->second.Reset();
  resolver_li_.erase(at);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Value> outcome;
  bool resolved = false;
  if (!thrown.IsEmpty()) {
    outcome = thrown;
  } else if (status == WEB0_PL_OK) {
    if (ValueFromSlot(&env_, ret).ToLocal(&outcome)) {
      resolved = true;
    } else {
      outcome = ErrorOf(isolate_,
                        "the plugin returned a value this card does not take");
    }
  } else {
    outcome = ErrorOf(isolate_, StatusText(status));
  }
  const bool settled =
      SettleResolver(isolate_, context, resolver, outcome, resolved, rethrow);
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
  const v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  // The entry goes before the promise rejects, as the settle of a future does.
  at->second.Reset();
  resolver_li_.erase(at);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  const bool settled = SettleResolver(
      isolate_, context, resolver,
      ErrorOf(isolate_, text), /*resolved=*/false, rethrow);
  async_.Settle(id);
  if (!settled) {
    LOG(WARNING) << "web0: the promise of a plugin future did not settle";
  }
  return settled;
}

}  // namespace web0
