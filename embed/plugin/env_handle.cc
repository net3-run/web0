#include "web0/plugin/plugin_env.h"

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/handle.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

// One call of a closure of the plugin, as the function the host made of it. The
// function may be called from any context of the isolate that holds it, so the
// context of this call is the one that runs the closure, not the one that made
// the function.
void ClosureCall(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the plugin context is gone")));
    return;
  }
  // The data of the function is the slot of its closure. A slot closed with its
  // context is no closure of this call.
  v8::Local<v8::Value> data;
  {
    v8::Local<v8::Data> raw = info.Data();
    if (!raw.IsEmpty() && raw->IsValue()) {
      data = raw.As<v8::Value>();
    }
  }
  auto* slot = data.IsEmpty() || !data->IsExternal()
                   ? nullptr
                   : static_cast<HandleSlot*>(data.As<v8::External>()->Value(
                         v8::kExternalPointerTypeTagDefault));
  if (!slot || slot->closed || !slot->call) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the closure is closed")));
    return;
  }
  // The arguments of the call cross as values: a closure has no descriptor to
  // declare their tags. The bytes of the slots the closure reads, of a private
  // slot among them, live until the call ends.
  const auto argc = static_cast<uint32_t>(info.Length());
  if (argc > WEB0_PL_MAX_ARGS) {
    ThrowType(isolate, "the closure takes too many arguments");
    return;
  }
  RetainFrame retain_frame(*self);
  std::array<web0_pl_slot_t, WEB0_PL_MAX_ARGS> slot_li;
  for (uint32_t at = 0; at < argc; ++at) {
    slot_li[at].tag = WEB0_PL_TAG_VALUE;
    slot_li[at].u.val = ValueWord(info[at]);
  }
  web0_pl_slot_t ret = {};
  web0_pl_status_t status = WEB0_PL_OK;
  {
    v8::TryCatch try_catch(isolate);
    {
      v8::MicrotasksScope microtasks(
          context, v8::MicrotasksScope::kDoNotRunMicrotasks);
      status = slot->call(self->env(), slot->data,
                          argc == 0 ? nullptr : slot_li.data(), argc, &ret);
    }
    if (try_catch.HasCaught()) {
      try_catch.ReThrow();
      return;
    }
  }
  if (ThrowStatus(isolate, status, "the closure is closed")) {
    return;
  }
  v8::Local<v8::Value> value;
  if (!ValueFromSlot(self->env(), ret).ToLocal(&value)) {
    web0::ThrowError(isolate,
                     "the plugin returned a value this card does not take");
    return;
  }
  info.GetReturnValue().Set(value);
}

web0_pl_status_t OwnNew(web0_pl_env_t env,
                        const void* type_id,
                        void* box,
                        size_t external_size,
                        web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || !type_id || !box) {
    return WEB0_PL_ERR_ARG;
  }
  // The bytes of the value are the word of the plugin: past what a value may
  // report, the host refuses it and the plugin keeps the box.
  if (external_size > WEB0_PL_MAX_EXTERNAL_BYTES) {
    return WEB0_PL_ERR_ARG;
  }
  // A type a plugin registered: the host drops the value with its `drop` and
  // names it in an error.
  const web0_pl_obj_desc_t* desc = PluginHost::Get().FindObj(type_id);
  if (!desc) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Object> object;
  if (!self->handle()
           .NewResource(self->context(), type_id, box, external_size,
                        desc->drop)
           .ToLocal(&object)) {
    return WEB0_PL_ERR_ARG;
  }
  *out = ValueSlot(ValueWord(object));
  return WEB0_PL_OK;
}

web0_pl_status_t OwnTake(web0_pl_env_t env,
                         web0_pl_value_t value,
                         const void* type_id,
                         void** out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || value == 0) {
    return WEB0_PL_ERR_ARG;
  }
  HandleSlot* slot = self->handle().ResourceOf(LocalOfWord(value), type_id);
  if (!slot) {
    return WEB0_PL_ERR_ARG;
  }
  return self->handle().Take(*slot, out);
}

web0_pl_status_t BorrowAt(web0_pl_env_t env,
                          web0_pl_value_t value,
                          const void* type_id,
                          int32_t exclusive,
                          void** out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || value == 0) {
    return WEB0_PL_ERR_ARG;
  }
  HandleSlot* slot = self->handle().ResourceOf(LocalOfWord(value), type_id);
  if (!slot) {
    return WEB0_PL_ERR_ARG;
  }
  return self->handle().Borrow(*slot, exclusive != 0, out);
}

web0_pl_status_t Attach(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        const web0_pl_slot_t* value) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value || obj == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> object = LocalOfWord(obj);
  if (object.IsEmpty() || !object->IsObject()) {
    ThrowType(self->isolate(),
              WantText("the private slot", "object", TypeName(object)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::Private> private_key;
  if (!self->handle()
           .PrivateOf(self->context(), key)
           .ToLocal(&private_key)) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> js;
  if (!ValueFromSlot(env, *value).ToLocal(&js)) {
    return WEB0_PL_ERR_ARG;
  }
  const v8::Maybe<bool> done =
      object.As<v8::Object>()->SetPrivate(self->context(), private_key, js);
  if (done.IsNothing()) {
    return WEB0_PL_THROW;
  }
  return done.FromJust() ? WEB0_PL_OK : WEB0_PL_ERR_ARG;
}

web0_pl_status_t Attached(web0_pl_env_t env,
                          web0_pl_value_t obj,
                          uint32_t key,
                          web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || obj == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> object = LocalOfWord(obj);
  if (object.IsEmpty() || !object->IsObject()) {
    ThrowType(self->isolate(),
              WantText("the private slot", "object", TypeName(object)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::Private> private_key;
  if (!self->handle()
           .PrivateOf(self->context(), key)
           .ToLocal(&private_key)) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Object> map = object.As<v8::Object>();
  const v8::Maybe<bool> has = map->HasPrivate(self->context(), private_key);
  if (has.IsNothing()) {
    return WEB0_PL_THROW;
  }
  *out = NoneSlot();
  if (!has.FromJust()) {
    return WEB0_PL_OK;
  }
  v8::Local<v8::Value> value;
  if (!map->GetPrivate(self->context(), private_key).ToLocal(&value)) {
    return WEB0_PL_THROW;
  }
  if (value.IsEmpty() || value->IsUndefined() || value->IsNull()) {
    return WEB0_PL_OK;
  }
  *out = ValueSlot(ValueWord(value));
  return WEB0_PL_OK;
}

web0_pl_handle_t Keep(web0_pl_env_t env, const web0_pl_slot_t* value) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value) {
    return 0;
  }
  v8::Local<v8::Value> js;
  if (!ValueFromSlot(env, *value).ToLocal(&js)) {
    return 0;
  }
  return self->handle().Keep(js, /* weak= */ false);
}

web0_pl_status_t Kept(web0_pl_env_t env,
                      web0_pl_handle_t handle,
                      web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> js;
  const web0_pl_status_t status =
      self->handle().GetKept(handle, /* weak= */ false, &js);
  if (status != WEB0_PL_OK) {
    return status;
  }
  *out = ValueSlot(ValueWord(js));
  return WEB0_PL_OK;
}

void DropKeep(web0_pl_env_t env, web0_pl_handle_t handle) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->handle().Drop(handle, /* weak= */ false);
}

web0_pl_handle_t WeakRef(web0_pl_env_t env, const web0_pl_slot_t* value) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value) {
    return 0;
  }
  v8::Local<v8::Value> js;
  if (!ValueFromSlot(env, *value).ToLocal(&js)) {
    return 0;
  }
  return self->handle().Keep(js, /* weak= */ true);
}

web0_pl_status_t WeakGet(web0_pl_env_t env,
                         web0_pl_handle_t handle,
                         web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> js;
  const web0_pl_status_t status =
      self->handle().GetKept(handle, /* weak= */ true, &js);
  if (status != WEB0_PL_OK) {
    return status;
  }
  *out = js.IsEmpty() ? NoneSlot() : ValueSlot(ValueWord(js));
  return WEB0_PL_OK;
}

void DropWeak(web0_pl_env_t env, web0_pl_handle_t handle) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->handle().Drop(handle, /* weak= */ true);
}

web0_pl_status_t CreateFn(web0_pl_env_t env,
                          const web0_pl_closure_desc_t* desc,
                          web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || !desc) {
    return WEB0_PL_ERR_ARG;
  }
  if (!Exact(*desc) || !desc->call) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> function;
  if (!self->handle()
           .NewFunction(self->context(), *desc, &ClosureCall)
           .ToLocal(&function)) {
    return WEB0_PL_ERR_ARG;
  }
  *out = ValueSlot(ValueWord(function));
  return WEB0_PL_OK;
}

web0_pl_value_t ObjNew(web0_pl_env_t env) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return 0;
  }
  return ValueWord(v8::Object::New(self->isolate()));
}

web0_pl_value_t ArrNew(web0_pl_env_t env, uint32_t len) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() ||
      len > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
    return 0;
  }
  return ValueWord(v8::Array::New(self->isolate(), static_cast<int>(len)));
}

web0_pl_status_t ObjGet(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        web0_pl_tag_t tag,
                        web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || obj == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> object = LocalOfWord(obj);
  if (object.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  const Place place = Place::Property(key);
  if (!object->IsObject()) {
    // A struct crossed as a value of another type: name both types.
    ThrowType(self->isolate(),
              WantText(place.text(), "object", TypeName(object)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::String> name;
  if (!KeyOf(self, key).ToLocal(&name)) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Object> map = object.As<v8::Object>();
  // An own property only: a name of the prototype, `toString` among them, is
  // no field of the plugin.
  const v8::Maybe<bool> own = map->HasOwnProperty(self->context(), name);
  if (own.IsNothing()) {
    return WEB0_PL_THROW;
  }
  *out = NoneSlot();
  if (!own.FromJust()) {
    return WEB0_PL_OK;
  }
  v8::Local<v8::Value> value;
  if (!map->Get(self->context(), name).ToLocal(&value)) {
    return WEB0_PL_THROW;
  }
  if (!SlotFromValue(env, value, tag, place, out)) {
    return WEB0_PL_THROW;
  }
  return WEB0_PL_OK;
}

web0_pl_status_t ObjSet(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        const web0_pl_slot_t* value) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value || obj == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> object = LocalOfWord(obj);
  if (object.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  const Place place = Place::Property(key);
  if (!object->IsObject()) {
    ThrowType(self->isolate(),
              WantText(place.text(), "object", TypeName(object)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::String> name;
  if (!KeyOf(self, key).ToLocal(&name)) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> js;
  if (!ValueFromSlot(env, *value).ToLocal(&js)) {
    return WEB0_PL_ERR_ARG;
  }
  // An own data property: no setter of the prototype runs, and a key as
  // `__proto__` stays a field instead of moving the prototype.
  const v8::Maybe<bool> done = object.As<v8::Object>()->CreateDataProperty(
      self->context(), name, js);
  if (done.IsNothing()) {
    return WEB0_PL_THROW;
  }
  return done.FromJust() ? WEB0_PL_OK : WEB0_PL_ERR_ARG;
}

web0_pl_status_t ArrGetBatch(web0_pl_env_t env,
                             web0_pl_value_t arr,
                             uint32_t at,
                             web0_pl_tag_t tag,
                             web0_pl_slot_t* out,
                             uint32_t len) {
  PluginContext* self = EnvContext(env);
  // The last index of the range must fit a u32, and the array is checked once.
  if (!self || self->is_closed() || !out || arr == 0 ||
      (len != 0 && len - 1 > std::numeric_limits<uint32_t>::max() - at)) {
    return WEB0_PL_ERR_ARG;
  }
  if (len == 0) {
    return WEB0_PL_OK;
  }
  v8::Local<v8::Value> array = LocalOfWord(arr);
  if (array.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  const Place place = Place::Element(at);
  if (!array->IsArray()) {
    ThrowType(self->isolate(),
              WantText(place.text(), "array", TypeName(array)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::Object> map = array.As<v8::Object>();
  const v8::Local<v8::Context> context = self->context();
  for (uint32_t i = 0; i < len; ++i) {
    const uint32_t index = at + i;
    const Place element = Place::Element(index);
    // A hole and an index past the end are no element of the array.
    const v8::Maybe<bool> own = map->HasOwnProperty(context, index);
    if (own.IsNothing()) {
      return WEB0_PL_THROW;
    }
    out[i] = NoneSlot();
    if (!own.FromJust()) {
      continue;
    }
    v8::Local<v8::Value> value;
    if (!map->Get(context, index).ToLocal(&value)) {
      return WEB0_PL_THROW;
    }
    if (!SlotFromValue(env, value, tag, element, &out[i])) {
      return WEB0_PL_THROW;
    }
  }
  return WEB0_PL_OK;
}

web0_pl_status_t ArrGet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        web0_pl_tag_t tag,
                        web0_pl_slot_t* out) {
  return ArrGetBatch(env, arr, at, tag, out, 1);
}

web0_pl_status_t ArrSetBatch(web0_pl_env_t env,
                             web0_pl_value_t arr,
                             uint32_t at,
                             const web0_pl_slot_t* value_li,
                             uint32_t len) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value_li || arr == 0 ||
      (len != 0 && len - 1 > std::numeric_limits<uint32_t>::max() - at)) {
    return WEB0_PL_ERR_ARG;
  }
  if (len == 0) {
    return WEB0_PL_OK;
  }
  v8::Local<v8::Value> array = LocalOfWord(arr);
  if (array.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  const Place place = Place::Element(at);
  if (!array->IsArray()) {
    ThrowType(self->isolate(),
              WantText(place.text(), "array", TypeName(array)));
    return WEB0_PL_THROW;
  }
  v8::Local<v8::Object> map = array.As<v8::Object>();
  const v8::Local<v8::Context> context = self->context();
  for (uint32_t i = 0; i < len; ++i) {
    v8::Local<v8::Value> js;
    if (!ValueFromSlot(env, value_li[i]).ToLocal(&js)) {
      return WEB0_PL_ERR_ARG;
    }
    const v8::Maybe<bool> done = map->CreateDataProperty(context, at + i, js);
    if (done.IsNothing()) {
      return WEB0_PL_THROW;
    }
    if (!done.FromJust()) {
      return WEB0_PL_ERR_ARG;
    }
  }
  return WEB0_PL_OK;
}

web0_pl_status_t ArrSet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        const web0_pl_slot_t* value) {
  return ArrSetBatch(env, arr, at, value, 1);
}

}  // namespace web0
