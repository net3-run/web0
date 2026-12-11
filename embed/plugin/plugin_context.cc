#include "web0/plugin/plugin_context.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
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
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

// The state of one event of a builtin subscription (1603). The host drops it
// on the thread of the context, once; the function of the page goes there.
struct BuiltinEvent {
  PluginContext* self = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;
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

v8::Local<v8::String> StringOf(v8::Isolate* isolate, std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.data(),
                                 v8::NewStringType::kNormal, text.size())
      .ToLocalChecked();
}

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

// The rectangle a result carries, as the object `bounds` answers with.
v8::Local<v8::Object> RectValue(v8::Isolate* isolate,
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

// The id a window argument names: a number, or an object with an `id`. 0 for
// no value, which is the window the context speaks for.
int64_t WindowIdOf(v8::Local<v8::Context> context, v8::Local<v8::Value> value) {
  if (value->IsNumber()) {
    int64_t id = 0;
    return value->IntegerValue(context).To(&id) ? id : 0;
  }
  if (!value->IsObject()) {
    return 0;
  }
  v8::Local<v8::Value> id;
  if (!value.As<v8::Object>()
           ->Get(context, StringOf(v8::Isolate::GetCurrent(), "id"))
           .ToLocal(&id) ||
      !id->IsNumber()) {
    return 0;
  }
  int64_t number = 0;
  return id->IntegerValue(context).To(&number) ? number : 0;
}

// The window id at `at`, where the call names one; 0 where it does not.
int64_t WindowIdArg(v8::Local<v8::Context> context,
                    const v8::FunctionCallbackInfo<v8::Value>& info,
                    int at) {
  return at < info.Length() ? WindowIdOf(context, info[at]) : 0;
}

bool IntArg(v8::Local<v8::Context> context,
            const v8::FunctionCallbackInfo<v8::Value>& info,
            int at,
            int32_t* out) {
  return at < info.Length() && info[at]->Int32Value(context).To(out);
}

bool BoolArg(const v8::FunctionCallbackInfo<v8::Value>& info,
             int at,
             bool* out) {
  if (at >= info.Length() || !info[at]->IsBoolean()) {
    return false;
  }
  *out = info[at]->BooleanValue(info.GetIsolate());
  return true;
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
};

bool ShapeOf(v8::Isolate* isolate,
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

// The kinds of events an `on` names: the mask of the ABI, or the names of the
// kinds in an array.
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
};

bool EventMaskOf(v8::Isolate* isolate,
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
  int32_t width = 0;
  int32_t height = 0;
  if (!number("width", &width) || !number("height", &height)) {
    *error = "width and height are numbers";
    return false;
  }
  op->bounds.width = width > 0 ? width : 0;
  op->bounds.height = height > 0 ? height : 0;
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

}  // namespace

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
  // where its events and their drops run (1302). The waker of the builtin
  // calls holds the sequence too, before it goes into the registration.
  scoped_refptr<base::SequencedTaskRunner> wake_runner = runner;
  HostContext info;
  info.kind = kind;
  info.origin = origin.Serialize();
  info.token_hi = token_hi;
  info.token_lo = token_lo;
  info.runner = std::move(runner);
  info.dispatch = this;
  info.deliver = &PluginContext::DeliverEvent;
  host_id_ = HostService::Get().RegisterContext(std::move(info));
  // A worker has no token of its own: the one window of its origin at the
  // moment it came up is the window it speaks for, and the grant stays what
  // it was. A window that goes away never hands it a capability (1603).
  if (kind_ == CallerKind::kWorker) {
    builtin_grant_ = GrantOfOrigin(origin_.Serialize()).value_or(0);
  }
  RegisterBuiltinWake(host_id_, this, alive_, std::move(wake_runner));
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
  if (context_.IsEmpty() || (!AnyAllowed() && !AnyBuiltin())) {
    return false;
  }
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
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
  web0_pl_event_t raw = {};
  raw.kind = event.kind;
  raw.window_id = event.window_id;
  raw.generation = event.generation;
  raw.state.bounds = {event.state.bounds.x, event.state.bounds.y,
                      event.state.bounds.width, event.state.bounds.height};
  raw.state.show = event.state.show;
  raw.state.on_top = event.state.on_top;
  raw.state.focused = event.state.focused;
  cb.call(&self->env_, cb.data, &raw);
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
  if (plugin.context_created && plugin.context_created(&env_) != WEB0_PL_OK) {
    // A context that was not initialized is not imported: a call would reach
    // state the plugin never made.
    failed_li_.insert(key);
    Throw("the plugin did not take a context: " + key);
    return false;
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
    v8::Local<v8::Function> function;
    if (!v8::Function::New(
             context, &PluginContext::CallCallback,
             v8::External::New(isolate_, const_cast<PluginFunction*>(&fn),
                               v8::kExternalPointerTypeTagDefault))
             .ToLocal(&function)) {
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
  // of `web0:app` need no capability, so they are never in this case.
  if (module.id == BuiltinModuleId::kWindow && export_li.empty()) {
    ThrowNamed("NotAllowed", origin_.Serialize() +
                                 " holds no capability of a window");
    return v8::MaybeLocal<v8::Object>();
  }
  for (const BuiltinExport* entry : export_li) {
    v8::Local<v8::Value> value;
    if (module.id == BuiltinModuleId::kWindow) {
      // A window function of the page: it starts a call of 1302 and answers a
      // Promise of it.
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
    if (call.result == BuiltinResult::kBounds) {
      const HostRect& bounds = result.state.bounds;
      outcome = RectValue(isolate_, context,
                          web0_pl_rect_t{bounds.x, bounds.y, bounds.width,
                                         bounds.height});
    } else {
      v8::Local<v8::Object> object = v8::Object::New(isolate_);
      object->Set(context, StringOf(isolate_, "id"),
                  v8::Number::New(isolate_, static_cast<double>(
                                               result.window_id)))
          .Check();
      outcome = object;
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
void PluginContext::BuiltinEventCall(web0_pl_env_t env,
                                     void* data,
                                     const web0_pl_event_t* event) {
  if (!env || !env->context || !data || !event) {
    return;
  }
  auto* self = static_cast<PluginContext*>(env->context);
  auto* entry = static_cast<BuiltinEvent*>(data);
  if (!entry->alive || !entry->alive->load() || entry->fn.IsEmpty() ||
      self->closed_) {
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
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  object->Set(context, StringOf(isolate, "kind"),
              v8::Number::New(isolate, event->kind)).Check();
  object->Set(context, StringOf(isolate, "id"),
              v8::Number::New(isolate, static_cast<double>(event->window_id)))
      .Check();
  object->Set(context, StringOf(isolate, "generation"),
              v8::Number::New(isolate, event->generation)).Check();
  object->Set(context, StringOf(isolate, "bounds"),
              RectValue(isolate, context, event->state.bounds)).Check();
  object->Set(context, StringOf(isolate, "show"),
              v8::Number::New(isolate, event->state.show)).Check();
  object->Set(context, StringOf(isolate, "on_top"),
              v8::Boolean::New(isolate, event->state.on_top != 0)).Check();
  object->Set(context, StringOf(isolate, "focused"),
              v8::Boolean::New(isolate, event->state.focused != 0)).Check();
  v8::TryCatch try_catch(isolate);
  v8::Local<v8::Value> arg = object;
  entry->fn.Get(isolate)
      ->Call(context, v8::Undefined(isolate), 1, &arg)
      .IsEmpty();
  if (try_catch.HasCaught()) {
    LOG(WARNING) << "web0: the event callback of a page threw";
  }
}

// static
void PluginContext::BuiltinCall(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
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
  BuiltinResult result = BuiltinResult::kId;
  if (name == "open") {
    std::string error;
    if (!OpenOptionsOf(isolate, context, info, self->BuiltinGrant(), &op,
                       &error)) {
      self->ThrowType(error);
      return;
    }
    op.kind = WindowOpKind::kCreate;
  } else if (name == "bounds" || name == "self") {
    op.kind = WindowOpKind::kBoundsGet;
    // `self` is the window of the caller itself: an argument it was given is
    // no window id.
    op.window_id = name == "self" ? 0 : WindowIdArg(context, info, 0);
    result = name == "bounds" ? BuiltinResult::kBounds : BuiltinResult::kId;
  } else if (name == "close") {
    op.kind = WindowOpKind::kClose;
    op.window_id = WindowIdArg(context, info, 0);
  } else if (name == "show") {
    op.kind = WindowOpKind::kShow;
    op.window_id = WindowIdArg(context, info, 0);
  } else if (name == "hide") {
    op.kind = WindowOpKind::kHide;
    op.window_id = WindowIdArg(context, info, 0);
  } else if (name == "drag") {
    op.kind = WindowOpKind::kDrag;
    op.window_id = WindowIdArg(context, info, 0);
  } else if (name == "move") {
    int32_t x = 0;
    int32_t y = 0;
    if (!IntArg(context, info, 0, &x) || !IntArg(context, info, 1, &y)) {
      self->ThrowType("move takes x and y");
      return;
    }
    op.kind = WindowOpKind::kMove;
    op.bounds.x = x;
    op.bounds.y = y;
    op.window_id = WindowIdArg(context, info, 2);
  } else if (name == "boundsSet") {
    if (info.Length() < 1 || !info[0]->IsObject()) {
      self->ThrowType("boundsSet takes a rectangle");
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
      self->ThrowType("boundsSet wants x, y, width and height");
      return;
    }
    op.kind = WindowOpKind::kBoundsSet;
    op.window_id = WindowIdArg(context, info, 1);
  } else if (name == "ignoreMouse") {
    if (!BoolArg(info, 0, &op.ignore_mouse) ||
        !BoolArg(info, 1, &op.forward_mouse)) {
      self->ThrowType("ignoreMouse takes two booleans");
      return;
    }
    op.kind = WindowOpKind::kIgnoreMouse;
    op.window_id = WindowIdArg(context, info, 2);
  } else if (name == "shapeSet") {
    if (info.Length() < 1 ||
        !ShapeOf(isolate, context, info[0], &op.shape, &op.shape_have)) {
      self->ThrowType("shapeSet takes an object of switches");
      return;
    }
    op.kind = WindowOpKind::kShapeSet;
    op.window_id = WindowIdArg(context, info, 1);
  } else if (name == "on") {
    uint32_t mask = 0;
    if (info.Length() < 2 || !info[1]->IsFunction() ||
        !EventMaskOf(isolate, context, info[0], &mask)) {
      self->ThrowType("on takes the kinds of events and a function");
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
        self->host_id_, WindowIdArg(context, info, 2), mask, callback,
        &subscription);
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
    int32_t subscription = 0;
    if (!IntArg(context, info, 0, &subscription)) {
      self->ThrowType("off takes the id of a subscription");
      return;
    }
    HostService::Get().Unsubscribe(self->host_id_,
                                   static_cast<uint64_t>(subscription));
    return;
  } else {
    self->Throw("NotAllowed: the module has no " + std::string(name));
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
