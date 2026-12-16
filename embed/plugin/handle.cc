#include "web0/plugin/handle.h"

#include <atomic>
#include <memory>
#include <string>
#include <utility>

#include "base/check.h"
#include "base/logging.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-template.h"
#include "v8/include/v8-value.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

PluginHandle::PluginHandle(v8::Isolate* isolate) : isolate_(isolate) {}

PluginHandle::~PluginHandle() {
  Close(isolate_);
}

HandleSlot* PluginHandle::SlotOf(v8::Local<v8::Value> value) const {
  if (value.IsEmpty() || !value->IsObject()) {
    return nullptr;
  }
  v8::Local<v8::Object> object = value.As<v8::Object>();
  // A plain object has no internal field, and reading one aborts.
  if (object->InternalFieldCount() < 1) {
    return nullptr;
  }
  // The field carries a pointer of the tag of a slot, or null: a value of
  // another embedder answers null instead of a pointer of ours.
  void* raw =
      object->GetAlignedPointerFromInternalField(isolate_, 0, kSlotTag);
  if (!raw) {
    return nullptr;
  }
  auto* slot = static_cast<HandleSlot*>(raw);
  // A closed slot names no value, and a slot of another context is no slot of
  // this one: a wrapper may outlive the context that made it.
  if (!slot || slot->owner != this || slot->closed) {
    return nullptr;
  }
  return slot;
}

HandleSlot* PluginHandle::ResourceOf(v8::Local<v8::Value> value,
                                     const void* type_id) const {
  HandleSlot* slot = SlotOf(value);
  if (!slot || slot->kind != HandleSlot::Kind::kResource ||
      slot->type_id != type_id) {
    return nullptr;
  }
  return slot;
}

v8::MaybeLocal<v8::Object> PluginHandle::NewResource(
    v8::Local<v8::Context> context,
    const void* type_id,
    void* data,
    size_t bytes,
    web0_pl_drop_t drop) {
  // A plugin reports the bytes of its value: a number past what a value may
  // hold is a bug of the plugin, and the host refuses the value.
  if (closed_ || !data || bytes > WEB0_PL_MAX_EXTERNAL_BYTES) {
    return v8::MaybeLocal<v8::Object>();
  }
  v8::Local<v8::ObjectTemplate> tmpl;
  if (!WrapperTemplate().ToLocal(&tmpl)) {
    return v8::MaybeLocal<v8::Object>();
  }
  // The internal field of an object is a slot of the cpp heap of the isolate: a
  // context without one holds no resource.
  if (!isolate_->GetCppHeap()) {
    LOG(ERROR) << "web0: the isolate has no cpp heap, a resource holds none";
    return v8::MaybeLocal<v8::Object>();
  }
  v8::Local<v8::Object> object;
  // A type with methods comes as an instance of its constructor: the methods
  // are on the prototype of the type, and the object names its slot the same
  // way as the one of a type without them (0308).
  const std::vector<PluginFunction>* method_li =
      PluginHost::Get().FindMethods(type_id);
  if (method_li && !method_li->empty()) {
    v8::Local<v8::Function> ctor;
    if (!ConstructorOf(context, type_id).ToLocal(&ctor) ||
        !ctor->NewInstance(context).ToLocal(&object)) {
      return v8::MaybeLocal<v8::Object>();
    }
  } else if (!tmpl->NewInstance(context).ToLocal(&object)) {
    return v8::MaybeLocal<v8::Object>();
  }
  HandleSlot* slot =
      AddSlot(HandleSlot::Kind::kResource, type_id, data, bytes, drop);
  if (!slot) {
    return v8::MaybeLocal<v8::Object>();
  }
  object->SetAlignedPointerInInternalField(0, slot, kSlotTag);
  // The wrapper keeps the object alive only while the plugin holds the value;
  // the first pass of its callback is the last time V8 touches the slot.
  slot->wrapper.Reset(isolate_, object);
  slot->wrapper.SetWeak(slot, &PluginHandle::OnWrapperGone,
                        v8::WeakCallbackType::kParameter);
  return object;
}

HandleSlot* PluginHandle::AddSlot(HandleSlot::Kind kind,
                                  const void* type_id,
                                  void* data,
                                  size_t bytes,
                                  web0_pl_drop_t drop) {
  auto* slot = new HandleSlot;
  slot->owner = this;
  slot->kind = kind;
  slot->type_id = type_id;
  slot->data = data;
  slot->drop = drop;
  slot->external_size = bytes;
  const uint64_t token = slot_li_.Add(slot);
  if (token == 0) {
    delete slot;
    return nullptr;
  }
  slot->at = HandleSlotTable::SlotOf(token);
  if (bytes != 0) {
    memory_.Increase(isolate_, bytes);
    slot->accounted = true;
  }
  return slot;
}

v8::MaybeLocal<v8::Value> PluginHandle::NewFunction(
    v8::Local<v8::Context> context,
    const web0_pl_closure_desc_t& desc,
    v8::FunctionCallback callback) {
  if (closed_ || !desc.call) {
    return v8::MaybeLocal<v8::Value>();
  }
  auto* slot = new HandleSlot;
  slot->owner = this;
  slot->kind = HandleSlot::Kind::kClosure;
  // The data of a closure may be null: the slot is closed by the flag, not by
  // the data.
  slot->data = desc.data;
  slot->drop = desc.drop;
  slot->call = desc.call;
  v8::Local<v8::Function> function;
  v8::Local<v8::Value> data =
      v8::External::New(isolate_, slot, v8::kExternalPointerTypeTagDefault);
  if (!v8::Function::New(context, callback, data).ToLocal(&function)) {
    delete slot;
    return v8::MaybeLocal<v8::Value>();
  }
  const uint64_t token = slot_li_.Add(slot);
  if (token == 0) {
    delete slot;
    return v8::MaybeLocal<v8::Value>();
  }
  slot->at = HandleSlotTable::SlotOf(token);
  slot->wrapper.Reset(isolate_, function);
  slot->wrapper.SetWeak(slot, &PluginHandle::OnWrapperGone,
                        v8::WeakCallbackType::kParameter);
  return function;
}

web0_pl_status_t PluginHandle::Take(HandleSlot& slot, void** out) {
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  // A closure has no box to take, and a closed slot no value.
  if (slot.closed || !slot.data || slot.kind != HandleSlot::Kind::kResource) {
    return WEB0_PL_ERR_CLOSED;
  }
  if (slot.exclusive || slot.shared != 0) {
    return WEB0_PL_ERR_BORROW;
  }
  Unaccount(slot, isolate_);
  *out = std::exchange(slot.data, nullptr);
  return WEB0_PL_OK;
}

web0_pl_status_t PluginHandle::Borrow(HandleSlot& slot,
                                      bool exclusive,
                                      void** out) {
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  if (slot.closed || !slot.data || slot.kind != HandleSlot::Kind::kResource) {
    return WEB0_PL_ERR_CLOSED;
  }
  if (exclusive ? (slot.exclusive || slot.shared != 0) : slot.exclusive) {
    return WEB0_PL_ERR_BORROW;
  }
  if (exclusive) {
    slot.exclusive = true;
  } else if (slot.shared < kMaxShared) {
    ++slot.shared;
  } else {
    // A count of borrows a call cannot hold is a bug of the plugin, not a
    // wrapped one.
    return WEB0_PL_ERR_BORROW;
  }
  borrow_li_.push_back(CallBorrow{&slot, exclusive});
  *out = slot.data;
  return WEB0_PL_OK;
}

size_t PluginHandle::EnterCall() {
  return borrow_li_.size();
}

void PluginHandle::LeaveCall(size_t mark) {
  while (borrow_li_.size() > mark) {
    const CallBorrow borrow = borrow_li_.back();
    borrow_li_.pop_back();
    if (borrow.exclusive) {
      borrow.slot->exclusive = false;
    } else if (borrow.slot->shared > 0) {
      --borrow.slot->shared;
    }
  }
}

v8::MaybeLocal<v8::Private> PluginHandle::PrivateOf(
    v8::Local<v8::Context> context,
    uint32_t key) {
  if (closed_ || key == 0) {
    return v8::MaybeLocal<v8::Private>();
  }
  if (key <= private_li_.size() && !private_li_[key - 1].IsEmpty()) {
    return private_li_[key - 1].Get(isolate_);
  }
  // A key the host never interned has no text, and no private slot.
  const std::string_view text = KeyText(key);
  if (text.empty()) {
    return v8::MaybeLocal<v8::Private>();
  }
  v8::Local<v8::String> name;
  if (!v8::String::NewFromUtf8(isolate_, text.data(), v8::NewStringType::kNormal,
                               static_cast<int>(text.size()))
           .ToLocal(&name)) {
    return v8::MaybeLocal<v8::Private>();
  }
  // The same text answers the same private symbol in the isolate: JS cannot
  // name it, and the plugin reaches it by the key it interned.
  v8::Local<v8::Private> key_of = v8::Private::ForApi(isolate_, name);
  if (private_li_.size() < key) {
    private_li_.resize(key);
  }
  private_li_[key - 1].Reset(isolate_, key_of);
  return key_of;
}

web0_pl_handle_t PluginHandle::Keep(v8::Local<v8::Value> value, bool weak) {
  if (closed_ || value.IsEmpty()) {
    return 0;
  }
  GlobalSlot entry;
  entry.weak = weak;
  entry.value.Reset(isolate_, value);
  if (weak) {
    // A phantom handle: V8 clears the global and leaves the handle in the table
    // to be read as a value that is gone.
    entry.value.SetWeak();
  }
  return global_li_.Add(std::move(entry));
}

web0_pl_status_t PluginHandle::GetKept(web0_pl_handle_t handle,
                                       bool weak,
                                       v8::Local<v8::Value>* out) {
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  GlobalSlot* entry = EntryOf(handle, weak);
  if (!entry) {
    return WEB0_PL_ERR_CLOSED;
  }
  *out = entry->value.IsEmpty() ? v8::Local<v8::Value>()
                                : entry->value.Get(isolate_);
  return WEB0_PL_OK;
}

void PluginHandle::Drop(web0_pl_handle_t handle, bool weak) {
  if (!EntryOf(handle, weak)) {
    return;
  }
  // The value of the entry leaves with the slot: a weak global is reset here,
  // on the thread of the isolate.
  global_li_.Release(handle);
}

void PluginHandle::Close(v8::Isolate* isolate) {
  if (closed_) {
    return;
  }
  closed_ = true;
  // The closures go first, then the resources: the plugin drops what it owns,
  // and no V8 call runs inside a drop.
  auto& slot_li = slot_li_.entry_li();
  for (const std::unique_ptr<HandleSlotTable::Entry>& entry : slot_li) {
    if (entry->live && entry->value->kind == HandleSlot::Kind::kClosure) {
      ReleaseData(*entry->value, isolate);
    }
  }
  for (const std::unique_ptr<HandleSlotTable::Entry>& entry : slot_li) {
    if (entry->live && entry->value->kind != HandleSlot::Kind::kClosure) {
      ReleaseData(*entry->value, isolate);
    }
  }
  // The memory of a slot stays with the wrapper object of its value: a wrapper
  // may be held by another context of the same isolate, and the callback of it,
  // the second pass, takes the memory. The slot is closed, so the object it
  // belongs to names no value from now on, and the first pass of the callback
  // still resets its handle. The table therefore lets the pointer go, not the
  // slot.
  for (const std::unique_ptr<HandleSlotTable::Entry>& entry : slot_li) {
    if (entry->live) {
      entry->value->owner = nullptr;
      entry->value->closed = true;
    }
  }
  slot_li_.Clear([](HandleSlot*) {});
  borrow_li_.clear();
  global_li_.Clear([](GlobalSlot& slot) { slot.value.Reset(); });
  for (v8::Global<v8::Private>& key : private_li_) {
    key.Reset();
  }
  private_li_.clear();
  for (auto& entry : ctor_li_) {
    entry.second.Reset();
  }
  ctor_li_.clear();
  wrapper_template_.Reset();
}

// static
void PluginHandle::OnWrapperGone(const v8::WeakCallbackInfo<HandleSlot>& info) {
  HandleSlot* slot = info.GetParameter();
  if (!slot) {
    return;
  }
  // The first pass may do nothing of V8 but reset the handle it was given, and
  // no JavaScript runs in the second one.
  slot->wrapper.Reset();
  info.SetSecondPassCallback(&PluginHandle::OnWrapperCollected);
}

// static
void PluginHandle::OnWrapperCollected(
    const v8::WeakCallbackInfo<HandleSlot>& info) {
  HandleSlot* slot = info.GetParameter();
  if (!slot) {
    return;
  }
  PluginHandle* owner = slot->owner;
  if (!owner) {
    // The context let the value go already, the data of it too: the memory of
    // the slot is all that is left.
    delete slot;
    return;
  }
  // The value of the plugin goes here, on the thread of the isolate, and the
  // wrapper is done with the slot.
  owner->ReleaseData(*slot, info.GetIsolate());
  owner->Erase(*slot);
}

PluginHandle::GlobalSlot* PluginHandle::EntryOf(web0_pl_handle_t handle,
                                                bool weak) {
  SlotTable<GlobalSlot, kTokenSlotBits>::Entry* entry = global_li_.Get(handle);
  if (!entry || entry->value.weak != weak) {
    return nullptr;
  }
  return &entry->value;
}

void PluginHandle::Unaccount(HandleSlot& slot, v8::Isolate* isolate) {
  if (!slot.accounted) {
    return;
  }
  slot.accounted = false;
  memory_.Decrease(isolate, slot.external_size);
}

void PluginHandle::ReleaseData(HandleSlot& slot, v8::Isolate* isolate) {
  Unaccount(slot, isolate);
  if (void* data = std::exchange(slot.data, nullptr)) {
    if (slot.drop) {
      slot.drop(data);
    }
  }
}

void PluginHandle::Erase(HandleSlot& slot) {
  // The table keeps the address of the slot until the wrapper of the value is
  // gone; the slot of the resource itself goes with the wrapper.
  slot_li_.ReleaseAt(slot.at);
  slot.owner = nullptr;
  delete &slot;
}

v8::MaybeLocal<v8::ObjectTemplate> PluginHandle::WrapperTemplate() {
  if (!wrapper_template_.IsEmpty()) {
    return wrapper_template_.Get(isolate_);
  }
  // An object of one internal field: the address of the slot of the resource.
  v8::Local<v8::ObjectTemplate> tmpl = v8::ObjectTemplate::New(isolate_);
  tmpl->SetInternalFieldCount(1);
  wrapper_template_.Reset(isolate_, tmpl);
  return tmpl;
}

v8::MaybeLocal<v8::Function> PluginHandle::ConstructorOf(
    v8::Local<v8::Context> context,
    const void* type_id) {
  if (const auto at = ctor_li_.find(type_id);
      at != ctor_li_.end() && !at->second.IsEmpty()) {
    return at->second.Get(isolate_);
  }
  std::vector<PluginFunction>* method_li =
      PluginHost::Get().FindMethods(type_id);
  const web0_pl_obj_desc_t* desc = PluginHost::Get().FindObj(type_id);
  if (!method_li || method_li->empty() || !desc || !desc->type_name ||
      !method_callback_) {
    return v8::MaybeLocal<v8::Function>();
  }
  // The constructor makes the instances of the type: it carries no callback of
  // its own, and `NewInstance` needs it to be constructible. A page never sees
  // the function, and `new T()` has no name to write. The methods are the
  // properties of the prototype, and a call with `new` of one throws.
  v8::Local<v8::FunctionTemplate> tmpl = v8::FunctionTemplate::New(isolate_);
  tmpl->SetClassName(StringOf(isolate_, desc->type_name));
  tmpl->InstanceTemplate()->SetInternalFieldCount(1);
  v8::Local<v8::ObjectTemplate> proto = tmpl->PrototypeTemplate();
  // A method is a property of the prototype, not of the object: `has` finds
  // it, an enumeration of the fields of the value does not.
  const auto attributes = static_cast<v8::PropertyAttribute>(v8::DontEnum);
  for (PluginFunction& method : *method_li) {
    // The fast entry rides on the template of the method, as the one of a
    // function does: Turboshaft calls it where the call site is optimized, and
    // the thunk of the host unwraps the receiver for it.
    const bool fast = method.fast_entry != nullptr;
    v8::Local<v8::FunctionTemplate> method_tmpl = v8::FunctionTemplate::New(
        isolate_, method_callback_,
        v8::External::New(isolate_, &method,
                          v8::kExternalPointerTypeTagDefault),
        v8::Local<v8::Signature>(), 0, v8::ConstructorBehavior::kThrow,
        v8::SideEffectType::kHasSideEffect, fast ? &method.c_fn : nullptr);
    proto->Set(StringOf(isolate_, method.name), method_tmpl, attributes);
  }
  v8::Local<v8::Function> ctor;
  if (!tmpl->GetFunction(context).ToLocal(&ctor)) {
    return v8::MaybeLocal<v8::Function>();
  }
  // The page makes no instance of its own: `obj.constructor` is undefined, and
  // only the host makes wrappers. The prototype object is the one of this
  // context, made once with the function.
  v8::Local<v8::Value> proto_value;
  if (!ctor->Get(context, StringOf(isolate_, "prototype"))
           .ToLocal(&proto_value) ||
      !proto_value->IsObject()) {
    return v8::MaybeLocal<v8::Function>();
  }
  const v8::Maybe<bool> reset = proto_value.As<v8::Object>()->Set(
      context, StringOf(isolate_, "constructor"), v8::Undefined(isolate_));
  if (reset.IsNothing() || !reset.FromMaybe(false)) {
    return v8::MaybeLocal<v8::Function>();
  }
  ctor_li_.emplace(type_id, v8::Global<v8::Function>(isolate_, ctor));
  return ctor;
}

}  // namespace web0
