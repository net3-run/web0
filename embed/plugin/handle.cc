#include "web0/plugin/handle.h"

#include <atomic>
#include <memory>
#include <string>
#include <utility>

#include "base/check.h"
#include "base/logging.h"
#include "base/rand_util.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-template.h"
#include "v8/include/v8-value.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

namespace {

v8::Local<v8::String> StringOf(v8::Isolate* isolate, std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.empty() ? "" : text.data(),
                                 v8::NewStringType::kNormal,
                                 static_cast<int>(text.size()))
      .ToLocalChecked();
}

}  // namespace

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
  if (!WrapperTemplate(context).ToLocal(&tmpl)) {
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
  slot->at = slot_li_.size();
  slot->kind = kind;
  slot->type_id = type_id;
  slot->data = data;
  slot->drop = drop;
  slot->external_size = bytes;
  slot_li_.push_back(slot);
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
  slot->at = slot_li_.size();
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
  slot_li_.push_back(slot);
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
    uint32_t key,
    std::string_view text) {
  // A key the host never interned has no text, and no private slot.
  if (closed_ || key == 0 || text.empty()) {
    return v8::MaybeLocal<v8::Private>();
  }
  if (const auto at = private_li_.find(key);
      at != private_li_.end() && !at->second.IsEmpty()) {
    return at->second.Get(isolate_);
  }
  v8::Local<v8::String> name;
  if (!v8::String::NewFromUtf8(isolate_, text.empty() ? "" : text.data(),
                               v8::NewStringType::kNormal, text.size())
           .ToLocal(&name)) {
    return v8::MaybeLocal<v8::Private>();
  }
  // The same text answers the same private symbol in the isolate: JS cannot
  // name it, and the plugin reaches it by the key it interned.
  v8::Local<v8::Private> key_of = v8::Private::ForApi(isolate_, name);
  private_li_[key].Reset(isolate_, key_of);
  return key_of;
}

web0_pl_handle_t PluginHandle::Keep(v8::Local<v8::Value> value, bool weak) {
  if (closed_ || value.IsEmpty()) {
    return 0;
  }
  size_t at = 0;
  if (!free_li_.empty()) {
    at = free_li_.back();
    free_li_.pop_back();
    // The generation of an entry that comes back is one no handle names: a
    // handle of the one before is closed.
    GlobalSlot& entry = global_li_[at];
    entry.generation = NextGeneration(entry.generation);
  } else {
    if (global_li_.size() > kMaxHandleSlot) {
      return 0;
    }
    global_li_.emplace_back();
    at = global_li_.size() - 1;
    // A generation starts at a random value of the process: a handle of another
    // context, or of an entry that was reused, names no value of this one.
    global_li_.back().generation =
        base::RandUint64() & kHandleGenerationMask;
  }
  GlobalSlot& entry = global_li_[at];
  entry.used = true;
  entry.weak = weak;
  entry.value.Reset(isolate_, value);
  if (weak) {
    // A phantom handle: V8 clears the global and leaves the handle in the table
    // to be read as a value that is gone.
    entry.value.SetWeak();
  }
  return PackHandle(at, entry.generation);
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
  GlobalSlot* entry = EntryOf(handle, weak);
  if (!entry) {
    return;
  }
  entry->value.Reset();
  entry->used = false;
  entry->weak = false;
  entry->generation = NextGeneration(entry->generation);
  free_li_.push_back(HandleSlotOf(handle));
}

void PluginHandle::Close(v8::Isolate* isolate) {
  if (closed_) {
    return;
  }
  closed_ = true;
  // The closures go first, then the resources: the plugin drops what it owns,
  // and no V8 call runs inside a drop.
  for (HandleSlot* slot : slot_li_) {
    if (slot->kind == HandleSlot::Kind::kClosure) {
      ReleaseData(*slot, isolate);
    }
  }
  for (HandleSlot* slot : slot_li_) {
    if (slot->kind != HandleSlot::Kind::kClosure) {
      ReleaseData(*slot, isolate);
    }
  }
  // The memory of a slot stays with the wrapper object of its value: a wrapper
  // may be held by another context of the same isolate, and the callback of it,
  // the second pass, takes the memory. The slot is closed, so the object it
  // belongs to names no value from now on, and the first pass of the callback
  // still resets its handle.
  for (HandleSlot* slot : slot_li_) {
    slot->owner = nullptr;
    slot->closed = true;
  }
  slot_li_.clear();
  borrow_li_.clear();
  for (GlobalSlot& entry : global_li_) {
    entry.value.Reset();
  }
  global_li_.clear();
  free_li_.clear();
  for (auto& entry : private_li_) {
    entry.second.Reset();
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
  const size_t at = HandleSlotOf(handle);
  if (at == kNoHandleSlot || at >= global_li_.size()) {
    return nullptr;
  }
  GlobalSlot& entry = global_li_[at];
  if (!entry.used || entry.weak != weak ||
      !HandleIs(handle, global_li_.size(), at, entry.generation)) {
    return nullptr;
  }
  return &entry;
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
  const size_t at = slot.at;
  HandleSlot* last = slot_li_.back();
  slot_li_[at] = last;
  last->at = at;
  slot_li_.pop_back();
  slot.owner = nullptr;
  delete &slot;
}

v8::MaybeLocal<v8::ObjectTemplate> PluginHandle::WrapperTemplate(
    v8::Local<v8::Context> context) {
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
    v8::Local<v8::FunctionTemplate> method_tmpl = v8::FunctionTemplate::New(
        isolate_, method_callback_,
        v8::External::New(isolate_, &method,
                          v8::kExternalPointerTypeTagDefault),
        v8::Local<v8::Signature>(), 0, v8::ConstructorBehavior::kThrow);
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
