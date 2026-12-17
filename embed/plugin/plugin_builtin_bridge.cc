#include "web0/plugin/plugin_context.h"

#include <atomic>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/task/sequenced_task_runner.h"
#include "v8/include/v8-array-buffer.h"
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
#include "web0/plugin/builtin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/host_channel.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"

namespace web0 {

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

namespace {

// The delegate of the serializer of a host message (1303). The channel of
// the messages passes values the structured clone of V8 takes and nothing
// else: no host object, no SharedArrayBuffer. The one thing the delegate has
// to answer is the refusal, which is a TypeError the page reads.
class MsgCloneDelegate final : public v8::ValueSerializer::Delegate {
 public:
  void ThrowDataCloneError(v8::Local<v8::String> message) override {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    ThrowType(isolate, v8::Local<v8::String>(message));
  }
};
}  // namespace

// The bytes of `value`, as the structured clone of V8 makes them. False where
// the value cannot go, with the TypeError of the refusal pending (1303). The
// buffers of `transfer_li` go by their id alone: the wire names each one, and
// the backing stores go out with the bytes, in the order of the ids (2002).
// The buffers stay whole here — the caller detaches them, after the service
// took the message with the stores in it, so a call the cap or the service
// refuses leaves the sender nothing short of its bytes.
bool SerializeMsgValue(
    v8::Isolate* isolate,
    v8::Local<v8::Context> context,
    v8::Local<v8::Value> value,
    const std::vector<v8::Local<v8::ArrayBuffer>>& transfer_li,
    std::vector<uint8_t>* out,
    std::vector<std::shared_ptr<v8::BackingStore>>* out_store_li) {
  MsgCloneDelegate delegate;
  v8::ValueSerializer serializer(isolate, &delegate);
  for (uint32_t at = 0; at < transfer_li.size(); ++at) {
    serializer.TransferArrayBuffer(at, transfer_li[at]);
    out_store_li->push_back(transfer_li[at]->GetBackingStore());
  }
  serializer.WriteHeader();
  if (!serializer.WriteValue(context, value).FromMaybe(false)) {
    out_store_li->clear();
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
// cannot be read is dropped, never thrown into the page (1303). The buffers
// of `store_li` come back as ArrayBuffers of the receiving isolate, in the
// order their ids went in (2002).
bool DeserializeMsgValue(
    v8::Isolate* isolate,
    v8::Local<v8::Context> context,
    const std::vector<uint8_t>& bytes,
    const std::vector<std::shared_ptr<v8::BackingStore>>& store_li,
    v8::Local<v8::Value>* out) {
  v8::ValueDeserializer deserializer(isolate, bytes.data(), bytes.size());
  if (!deserializer.ReadHeader(context).FromMaybe(false)) {
    return false;
  }
  for (uint32_t at = 0; at < store_li.size(); ++at) {
    deserializer.TransferArrayBuffer(at,
                                     v8::ArrayBuffer::New(isolate, store_li[at]));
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
  // The drain asks the service for every token of the map at once: the finds
  // and the takes of the ready slots are one critical section there, where a
  // take per call took the lock once each (2505). The calls the service took
  // come out of the map before a promise settles: a settle runs the
  // microtasks of the page, and a call they start inserts another entry into
  // the map.
  struct Taken {
    BuiltinCallEntry call;
    HostResult result;
    web0_pl_status_t status;
  };
  std::vector<uint64_t> token_li;
  token_li.reserve(builtin_call_li_.size());
  for (const auto& [token, entry] : builtin_call_li_) {
    token_li.push_back(token);
  }
  std::vector<HostService::ReadyCall> ready_li =
      HostService::Get().TakeReadyCalls(record_->id, token_li);
  std::vector<Taken> taken_li;
  taken_li.reserve(ready_li.size());
  for (HostService::ReadyCall& ready : ready_li) {
    const auto at = builtin_call_li_.find(ready.token);
    taken_li.push_back(Taken{std::move(at->second), std::move(ready.result),
                             ready.status});
    builtin_call_li_.erase(at);
  }
  bool settled = false;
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
  // thread of the page. The client delivers the messages of the startup
  // script through the record of the context and never calls this; a page
  // may call it with the channel and a value of its own, which reaches its
  // own callbacks and nothing else — the value carries no way to another
  // window or to a subscription of another context.
  v8::Isolate* isolate = info.GetIsolate();
  v8::TryCatch try_catch(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    return;
  }
  if (info.Length() < 1 || !info[0]->IsString()) {
    LOG(WARNING) << "web0: a message for a page is not a channel";
    return;
  }
  v8::String::Utf8Value channel(isolate, info[0]);
  if (!*channel) {
    return;
  }
  HostMessage message;
  message.channel.assign(*channel, channel.length());
  // A call that named no value carries none: the callbacks read undefined.
  v8::Local<v8::Value> data =
      info.Length() > 1 ? info[1] : v8::Undefined(isolate).As<v8::Value>();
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
  } else if (!DeserializeMsgValue(isolate, context, message.bytes,
                                  message.store_li, &data)) {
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

}  // namespace web0
