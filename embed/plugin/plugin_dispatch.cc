#include "web0/plugin/plugin_context.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/logging.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "web0/plugin/callback.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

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

}  // namespace web0
