#include "web0/plugin/plugin_context.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "web0/client/plugin_platform.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"

namespace web0 {

namespace {

// The platform of the process, where `Platform()` reads it: the client's own,
// or the one of a test of the plugin layer. It is set before the first context
// and lives as long as the process.
const PluginPlatform* g_platform = nullptr;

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

}  // namespace

const PluginPlatform& Platform() {
  return *g_platform;
}

void SetPlatformForTest(const PluginPlatform* platform) {
  g_platform = platform;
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
  // Every context carries the receiver of the host channel (1303, 2002): the
  // service hands a message here, on this sequence — the posts of the pages
  // to the startup script, the sends of the startup script to the page of
  // the frame token. A kind a direction does not name is never targeted.
  record_->msg_deliver = &PluginContext::BuiltinMsgDeliver;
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
    // The receiver of the messages of the startup script (1303, 2002). The
    // client delivers those through the record of the context, so this is a
    // way in for the page alone: a page that calls it reaches the callbacks
    // of its own subscriptions, which is no way to a message of another
    // window or of the startup script itself. The attributes are the ones of
    // `__web0Bind`: a page can call it, but it cannot take it down, and it
    // does not show in a walk of the global.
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

}  // namespace web0
