#include "web0/plugin/plugin_env.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-internal.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-typed-array.h"
#include "v8/include/v8-value.h"
#include "web0/plugin/fast_call.h"
#include "web0/plugin/handle.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

namespace {

web0_pl_slot_t NoneSlot() {
  web0_pl_slot_t slot = {};
  slot.tag = WEB0_PL_TAG_NONE;
  return slot;
}

// The slot of a value of the call.
web0_pl_slot_t ValueSlot(web0_pl_value_t word) {
  web0_pl_slot_t slot = {};
  slot.tag = WEB0_PL_TAG_VALUE;
  slot.u.val = word;
  return slot;
}

// The keys of the process: a text interned once keeps its id everywhere.
struct KeyTable {
  base::Lock lock;
  std::map<std::string, uint32_t, std::less<>> id_of;
  std::vector<std::string> text_li;
};

KeyTable& Keys() {
  static base::NoDestructor<KeyTable> table;
  return *table;
}

uint32_t InternKey(std::string_view text) {
  KeyTable& keys = Keys();
  base::AutoLock lock(keys.lock);
  if (const auto at = keys.id_of.find(text); at != keys.id_of.end()) {
    return at->second;
  }
  // 0 is not a key.
  const auto id = static_cast<uint32_t>(keys.text_li.size()) + 1;
  keys.text_li.emplace_back(text);
  keys.id_of.emplace(keys.text_li.back(), id);
  return id;
}

// The text of a key of the process, empty where the id is not one.
std::string KeyText(uint32_t id) {
  KeyTable& keys = Keys();
  base::AutoLock lock(keys.lock);
  if (id == 0 || id > keys.text_li.size()) {
    return std::string();
  }
  return keys.text_li[id - 1];
}

// The context of an env: the identity of the context the ABI hands out.
PluginContext* EnvContext(web0_pl_env_t env) {
  return env ? static_cast<PluginContext*>(env->context) : nullptr;
}

// The bytes of a text cross as a length the V8 API takes as an int: a longer one
// is cut, and a null pointer with bytes is a bug of the plugin.
constexpr size_t kMaxTextLen =
    static_cast<size_t>(std::numeric_limits<int>::max());

std::string_view TextOf(const char* data, size_t len) {
  if (!data || len == 0) {
    return std::string_view();
  }
  return std::string_view(data, std::min(len, kMaxTextLen));
}

v8::Local<v8::String> StringOf(v8::Isolate* isolate, std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.empty() ? "" : text.data(),
                                 v8::NewStringType::kNormal,
                                 static_cast<int>(text.size()))
      .ToLocalChecked();
}

v8::Local<v8::Value> LocalOfWord(web0_pl_value_t word) {
  static_assert(sizeof(v8::Local<v8::Value>) == sizeof(web0_pl_value_t));
  v8::Local<v8::Value> value;
  UNSAFE_BUFFERS(std::memcpy(&value, &word, sizeof(value)));
  return value;
}

std::string_view TypeName(v8::Local<v8::Value> value) {
  if (value->IsUndefined()) {
    return "undefined";
  }
  if (value->IsNull()) {
    return "null";
  }
  if (value->IsBoolean()) {
    return "boolean";
  }
  if (value->IsNumber()) {
    return "number";
  }
  if (value->IsBigInt()) {
    return "bigint";
  }
  if (value->IsString()) {
    return "string";
  }
  if (value->IsSymbol()) {
    return "symbol";
  }
  if (value->IsFunction()) {
    return "function";
  }
  if (value->IsArray()) {
    return "array";
  }
  if (value->IsObject()) {
    return "object";
  }
  return "value";
}

// The greatest integer a JS number holds exactly. A return value inside it
// crosses as a Number, past it as a BigInt, as the argument side reads both.
constexpr double kMaxSafeInteger = 9007199254740992.0;
constexpr int64_t kMaxSafeIntegerInt = 9007199254740992LL;
constexpr uint64_t kMaxSafeIntegerUint = 9007199254740992ULL;

constexpr bool FitsNumber(int64_t value) {
  return value >= -kMaxSafeIntegerInt && value <= kMaxSafeIntegerInt;
}

constexpr bool FitsUnsignedInteger(uint64_t value) {
  return value <= kMaxSafeIntegerUint;
}

static_assert(kMaxSafeIntegerInt == static_cast<int64_t>(kMaxSafeInteger));
static_assert(FitsNumber(kMaxSafeIntegerInt));
static_assert(!FitsNumber(kMaxSafeIntegerInt + 1));
static_assert(FitsNumber(-kMaxSafeIntegerInt));
static_assert(!FitsNumber(-kMaxSafeIntegerInt - 1));
static_assert(FitsUnsignedInteger(kMaxSafeIntegerUint));
static_assert(!FitsUnsignedInteger(kMaxSafeIntegerUint + 1));

bool IsIntegral(double number) {
  return std::isfinite(number) && std::trunc(number) == number;
}

bool ThrowType(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::TypeError(StringOf(isolate, text)));
  return false;
}

bool ThrowPlain(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::Error(StringOf(isolate, text)));
  return false;
}

bool ThrowRange(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::RangeError(StringOf(isolate, text)));
  return false;
}

// The message of a value that does not fit: "add: the argument "a" wants
// number, got string".
std::string WantText(std::string_view label,
                     std::string_view want,
                     std::string_view got) {
  std::string text(label);
  text.append(" wants ");
  text.append(want);
  if (!got.empty()) {
    text.append(", got ");
    text.append(got);
  }
  return text;
}

// The message of a value outside what the tag holds.
std::string RangeText(std::string_view label, std::string_view tag) {
  std::string text(label);
  text.append(" is out of the range of ");
  text.append(tag);
  return text;
}

// The bytes of an `ArrayBuffer` or one of its views: the store, the offset and
// the length of the value. A shared buffer is refused both ways: another thread
// may change its bytes under a shared borrow, and an exclusive borrow of it is
// no exclusive borrow at all. `writable` also refuses a buffer the plugin may not
// write in place: a detached one, an immutable one and one JS may resize.
struct BufferBytes {
  std::shared_ptr<v8::BackingStore> store;
  size_t offset = 0;
  size_t len = 0;
};

bool BytesOf(v8::Local<v8::Value> value, bool writable, BufferBytes* out) {
  v8::Local<v8::ArrayBufferBase> buffer;
  if (value->IsArrayBuffer()) {
    buffer = value.As<v8::ArrayBuffer>();
    out->len = buffer->ByteLength();
  } else if (value->IsArrayBufferView()) {
    const auto view = value.As<v8::ArrayBufferView>();
    buffer = view->GetBuffer();
    out->offset = view->ByteOffset();
    out->len = view->ByteLength();
  } else {
    return false;
  }
  if (buffer->IsShared()) {
    return false;
  }
  if (writable && (buffer->WasDetached() || buffer->IsImmutable() ||
                   buffer->IsResizableByUserJavaScript())) {
    return false;
  }
  // The store is read at the borrow point: a view may have been materialized in
  // the heap of V8, and the buffer may have been detached, after the value came
  // in.
  out->store = buffer->GetBackingStore();
  const size_t size = out->store->ByteLength();
  if (out->offset > size || out->len > size - out->offset) {
    return false;
  }
  return out->len == 0 || out->store->Data() != nullptr;
}

// The first byte of a buffer, null for an empty one: the bytes live as long as
// the store does.
const uint8_t* DataOf(const BufferBytes& bytes) {
  if (bytes.len == 0) {
    return nullptr;
  }
  return UNSAFE_BUFFERS(static_cast<const uint8_t*>(bytes.store->Data()) +
                        bytes.offset);
}

v8::MaybeLocal<v8::String> KeyOf(PluginContext* self, uint32_t id) {
  v8::Isolate* isolate = self->isolate();
  std::map<uint32_t, v8::Global<v8::String>>& cache = self->key_li();
  if (const auto at = cache.find(id);
      at != cache.end() && !at->second.IsEmpty()) {
    return at->second.Get(isolate);
  }
  const std::string text = KeyText(id);
  if (text.empty()) {
    return v8::MaybeLocal<v8::String>();
  }
  v8::Local<v8::String> key;
  if (!v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal,
                               text.size())
           .ToLocal(&key)) {
    return v8::MaybeLocal<v8::String>();
  }
  cache[id].Reset(isolate, key);
  return key;
}

uint32_t KeyIntern(web0_pl_env_t env, const char* key, size_t len) {
  if (!EnvContext(env) || !key || len == 0) {
    return 0;
  }
  return InternKey(std::string_view(key, len));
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

web0_pl_status_t ArrGet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        web0_pl_tag_t tag,
                        web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out || arr == 0) {
    return WEB0_PL_ERR_ARG;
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
  // A hole and an index past the end are no element of the array.
  const v8::Maybe<bool> own = map->HasOwnProperty(self->context(), at);
  if (own.IsNothing()) {
    return WEB0_PL_THROW;
  }
  *out = NoneSlot();
  if (!own.FromJust()) {
    return WEB0_PL_OK;
  }
  v8::Local<v8::Value> value;
  if (!map->Get(self->context(), at).ToLocal(&value)) {
    return WEB0_PL_THROW;
  }
  if (!SlotFromValue(env, value, tag, place, out)) {
    return WEB0_PL_THROW;
  }
  return WEB0_PL_OK;
}

web0_pl_status_t ArrSet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        const web0_pl_slot_t* value) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !value || arr == 0) {
    return WEB0_PL_ERR_ARG;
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
  v8::Local<v8::Value> js;
  if (!ValueFromSlot(env, *value).ToLocal(&js)) {
    return WEB0_PL_ERR_ARG;
  }
  const v8::Maybe<bool> done =
      array.As<v8::Object>()->CreateDataProperty(self->context(), at, js);
  if (done.IsNothing()) {
    return WEB0_PL_THROW;
  }
  return done.FromJust() ? WEB0_PL_OK : WEB0_PL_ERR_ARG;
}

void ThrowError(web0_pl_env_t env,
                web0_pl_err_kind_t kind,
                const char* message,
                size_t message_len,
                const char* class_name,
                size_t class_name_len,
                int32_t code,
                int32_t has_code) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  v8::Isolate* isolate = self->isolate();
  const std::string_view text = TextOf(message, message_len);
  v8::Local<v8::String> text_of_message = StringOf(isolate, text);
  // A code and a class are properties the error wears; the prototype stays
  // the one of the class of `kind`, which carries the stack.
  const auto annotate = [&](v8::Local<v8::Value> error) {
    v8::Local<v8::Object> object = error.As<v8::Object>();
    if (has_code != 0) {
      static_cast<void>(object->Set(self->context(), StringOf(isolate, "code"),
                                     v8::Integer::New(isolate, code)));
    }
    if (class_name && class_name_len != 0) {
      static_cast<void>(object->Set(self->context(),
                                    StringOf(isolate, "name"),
                                    StringOf(isolate, TextOf(class_name,
                                                             class_name_len))));
    }
  };
  switch (kind) {
    case WEB0_PL_ERR_KIND_TYPE: {
      v8::Local<v8::Value> error =
          v8::Exception::TypeError(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
    case WEB0_PL_ERR_KIND_RANGE: {
      v8::Local<v8::Value> error =
          v8::Exception::RangeError(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
    case WEB0_PL_ERR_KIND_CUSTOM:
    case WEB0_PL_ERR_KIND_ERROR:
    default: {
      v8::Local<v8::Value> error = v8::Exception::Error(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
  }
}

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
  RetainFrame retain_frame(*self);
  std::vector<web0_pl_slot_t> slot_li(argc);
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
                          slot_li.empty() ? nullptr : slot_li.data(), argc,
                          &ret);
    }
    if (try_catch.HasCaught()) {
      try_catch.ReThrow();
      return;
    }
  }
  if (status == WEB0_PL_THROW) {
    ThrowPlain(isolate, "the plugin threw");
    return;
  }
  if (status == WEB0_PL_ERR_CLOSED) {
    ThrowType(isolate, "the closure is closed");
    return;
  }
  if (status == WEB0_PL_ERR_BORROW) {
    ThrowType(isolate, "the resource is borrowed");
    return;
  }
  if (status == WEB0_PL_ERR_ABI) {
    ThrowPlain(isolate, "the plugin and this client do not share an ABI");
    return;
  }
  if (status == WEB0_PL_ERR_ARG) {
    ThrowType(isolate, "the plugin was given an argument it does not take");
    return;
  }
  if (status != WEB0_PL_OK) {
    ThrowPlain(isolate, "the plugin failed: " + std::to_string(status));
    return;
  }
  v8::Local<v8::Value> value;
  if (!ValueFromSlot(self->env(), ret).ToLocal(&value)) {
    ThrowPlain(isolate, "the plugin returned a value this card does not take");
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
           .PrivateOf(self->context(), key, KeyText(key))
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
           .PrivateOf(self->context(), key, KeyText(key))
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
  if (WEB0_PL_ABI_MAJOR(desc->abi_version) !=
          WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      desc->struct_size < WEB0_PL_FIELD_END(web0_pl_closure_desc_t, drop) ||
      !desc->call) {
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

// The bytes the plugin fills (0305). The host allocates them inside the sandbox
// of V8, because a backing store of an ArrayBuffer may not point outside it.

// The greatest number of bytes a buffer of this build holds: the limit of an
// ArrayBuffer under the sandbox is the one of its typed arrays.
constexpr size_t MaxBufferLen = v8::Uint8Array::kMaxLength;
static_assert(MaxBufferLen == v8::ArrayBuffer::kMaxByteLength);

// The Uint8Array of `store`, the first `len` of its bytes exposed: on OK the
// host owns the store, and JS frees it once no value holds it.
web0_pl_status_t StoreValue(PluginContext* self,
                            std::unique_ptr<v8::BackingStore> store,
                            size_t len,
                            web0_pl_slot_t* out) {
  std::shared_ptr<v8::BackingStore> shared(std::move(store));
  v8::Local<v8::ArrayBuffer> buffer =
      v8::ArrayBuffer::New(self->isolate(), std::move(shared));
  v8::Local<v8::Uint8Array> view = v8::Uint8Array::New(buffer, 0, len);
  if (view.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  *out = ValueSlot(ValueWord(view));
  return WEB0_PL_OK;
}

web0_pl_status_t BufAlloc(web0_pl_env_t env,
                          size_t len,
                          uint8_t** data,
                          uint64_t* token) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !data || !token) {
    return WEB0_PL_ERR_ARG;
  }
  if (len > MaxBufferLen) {
    return WEB0_PL_ERR_ARG;
  }
  // The bytes are zeroed: the plugin may read them before it writes, and a
  // commit hands the whole allocation to JS. The cost is the one of the zeroing
  // of a fresh mapping, which the allocator of a backing store pays anyway.
  std::unique_ptr<v8::BackingStore> store = v8::ArrayBuffer::NewBackingStore(
      self->isolate(), len,
      v8::BackingStoreInitializationMode::kZeroInitialized,
      v8::BackingStoreOnFailureMode::kReturnNull);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  const uint64_t id = self->buffer().AddPending(std::move(store), len, data);
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *token = id;
  return WEB0_PL_OK;
}

web0_pl_status_t BufCommit(web0_pl_env_t env,
                           uint64_t token,
                           size_t len,
                           web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  // The commit wraps all the bytes that were allocated: a shorter length would
  // expose the ArrayBuffer as longer than what the plugin filled, and the
  // commit leaves an allocation it refuses with the plugin.
  size_t allocated = 0;
  if (!self->buffer().PendingLen(token, &allocated) || len != allocated) {
    return WEB0_PL_ERR_ARG;
  }
  std::unique_ptr<v8::BackingStore> store =
      self->buffer().TakePending(token);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  return StoreValue(self, std::move(store), len, out);
}

void BufAbort(web0_pl_env_t env, uint64_t token) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->buffer().Abort(token);
}

web0_pl_status_t BufNew(web0_pl_env_t env,
                        const uint8_t* data,
                        size_t len,
                        web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  if ((!data && len != 0) || len > MaxBufferLen) {
    return WEB0_PL_ERR_ARG;
  }
  std::unique_ptr<v8::BackingStore> store = v8::ArrayBuffer::NewBackingStore(
      self->isolate(), len,
      v8::BackingStoreInitializationMode::kUninitialized,
      v8::BackingStoreOnFailureMode::kReturnNull);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  // One copy: the plugin keeps its own bytes, the host keeps these.
  if (len != 0) {
    UNSAFE_BUFFERS(std::memcpy(store->Data(), data, len));
  }
  return StoreValue(self, std::move(store), len, out);
}

web0_pl_status_t BufPin(web0_pl_env_t env,
                        web0_pl_value_t value,
                        const uint8_t** data,
                        size_t* len,
                        web0_pl_buf_pin_t* pin) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !data || !len || !pin || value == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> bytes = LocalOfWord(value);
  if (bytes.IsEmpty() ||
      (!bytes->IsArrayBuffer() && !bytes->IsArrayBufferView())) {
    return WEB0_PL_ERR_ARG;
  }
  // A pin is a borrow that outlives the call: the same buffers the exclusive
  // borrow refuses are the ones JS or another thread may change under it.
  BufferBytes view;
  if (!BytesOf(bytes, /* writable= */ true, &view)) {
    return WEB0_PL_ERR_ARG;
  }
  const uint8_t* first = DataOf(view);
  const web0_pl_buf_pin_t id = self->buffer().Pin(std::move(view.store));
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *data = first;
  *len = view.len;
  *pin = id;
  return WEB0_PL_OK;
}

void BufUnpin(web0_pl_env_t env, web0_pl_buf_pin_t pin) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->buffer().Unpin(pin);
}

web0_pl_buf_live_t* BufLive(web0_pl_env_t env) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return nullptr;
  }
  return self->buffer().AcquireLive();
}

void BufLiveRelease(web0_pl_buf_live_t* live) {
  BufferTable::ReleaseLive(live);
}

int32_t BufLiveAlive(const web0_pl_buf_live_t* live) {
  return live && live->alive.load(std::memory_order_acquire) != 0 ? 1 : 0;
}

// The work of a plugin on a thread of the pool (0306): the thread has no env,
// no V8 and no call of the host, and the allocation of the plugin frees there
// once, after the work or in place of it (async_task.h).
web0_pl_status_t SpawnBlocking(web0_pl_env_t env,
                               const web0_pl_blocking_desc_t* desc) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !desc) {
    return WEB0_PL_ERR_ARG;
  }
  // The length decides before a field past the struct of the plugin is read.
  if (WEB0_PL_ABI_MAJOR(desc->abi_version) !=
          WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      desc->struct_size < WEB0_PL_FIELD_END(web0_pl_blocking_desc_t, drop) ||
      !desc->run) {
    return WEB0_PL_ERR_ARG;
  }
  // The local reference keeps the block alive while the pool may refuse the
  // task, and the closure takes a copy: the drop runs exactly once, on this
  // thread where the pool is gone, or on the thread of the pool.
  scoped_refptr<BlockingTask> task = base::MakeRefCounted<BlockingTask>(*desc);
  const bool posted = base::ThreadPool::PostTask(
      FROM_HERE, {base::TaskPriority::USER_VISIBLE, base::MayBlock()},
      base::BindOnce(&BlockingTask::Run, task));
  if (!posted) {
    // The pool takes no work: the block frees here, once, and the descriptor
    // of the task carries nothing to free from now on.
    task->DropNow();
  }
  return WEB0_PL_OK;
}

// The windows and the UI thread (1302). The entries read the identity of the
// context and hand the call to the host service, which posts it to the UI
// thread and wakes the plugin when the result is there.

// The text of a span, empty for none.
std::string TextOfSpan(web0_pl_str_t span) {
  return std::string(TextOf(span.data, span.len));
}

// The context of an env, where it is live.
PluginContext* LiveContext(web0_pl_env_t env) {
  PluginContext* self = EnvContext(env);
  return self && !self->is_closed() && self->host_id() != 0 ? self : nullptr;
}

// Starts a window operation: the caller struct is the shape this ABI reads,
// and the identity of the caller is the one of the context.
web0_pl_status_t StartWindowOp(web0_pl_env_t env,
                               const web0_pl_caller_t* caller,
                               WindowOp op,
                               const web0_pl_call_t* call,
                               web0_pl_call_token_t* out_token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out_token) {
    return WEB0_PL_ERR_ARG;
  }
  if (!CallerStructOkay(caller) || !CallStructOkay(call)) {
    return WEB0_PL_ERR_ABI;
  }
  // The window id of the struct is a hint for the host alone: the UI thread
  // resolves a page from the token of its frame.
  op.caller.window_id = caller ? caller->window_id : 0;
  return HostService::Get().StartOp(self->host_id(), std::move(op), call,
                                    out_token);
}

web0_pl_status_t CallerGet(web0_pl_env_t env, web0_pl_caller_t* out) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  if (!CallerStructOkay(out)) {
    return WEB0_PL_ERR_ABI;
  }
  HostCaller caller;
  if (!HostService::Get().CallerOf(self->host_id(), &caller)) {
    return WEB0_PL_ERR_STATE;
  }
  // The origin is borrowed for the call: the thread keeps the bytes the
  // plugin reads after this entry returns.
  static thread_local std::string origin;
  origin = std::move(caller.origin);
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(web0_pl_caller_t);
  out->kind = static_cast<int32_t>(caller.kind);
  out->window_id = caller.window_id;
  out->context = caller.context;
  out->token_hi = caller.token_hi;
  out->token_lo = caller.token_lo;
  out->origin = web0_pl_str_t{origin.c_str(), origin.size()};
  return WEB0_PL_OK;
}

web0_pl_status_t WindowCap(web0_pl_env_t env, uint32_t* out) {
  if (!LiveContext(env)) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  *out = HostService::Get().Capabilities();
  return WEB0_PL_OK;
}

web0_pl_status_t WindowCreate(web0_pl_env_t env,
                              const web0_pl_caller_t* caller,
                              const web0_pl_window_options_t* options,
                              const web0_pl_call_t* call,
                              web0_pl_call_token_t* out_token) {
  if (!options) {
    return WEB0_PL_ERR_ARG;
  }
  if (WEB0_PL_ABI_MAJOR(options->abi_version) !=
          WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      options->struct_size <
          WEB0_PL_FIELD_END(web0_pl_window_options_t, cap)) {
    return WEB0_PL_ERR_ABI;
  }
  if ((options->trust != WEB0_PL_TRUST_APP &&
       options->trust != WEB0_PL_TRUST_WEB) ||
      (options->nav != WEB0_PL_NAV_EXTERNAL &&
       options->nav != WEB0_PL_NAV_DENY && options->nav != WEB0_PL_NAV_ALLOW) ||
      !ShapeBitsKnown(options->shape, options->shape_have)) {
    return WEB0_PL_ERR_ARG;
  }
  WindowOp op;
  op.kind = WindowOpKind::kCreate;
  op.url = TextOfSpan(options->url);
  op.bounds = HostRect{options->bounds.x, options->bounds.y,
                       options->bounds.width, options->bounds.height};
  op.trust = options->trust;
  op.nav = options->nav;
  op.shape = options->shape;
  op.shape_have = options->shape_have;
  op.cap = options->cap;
  // The options of 1303, read once the ask is long enough to hold them: a
  // plugin of an older minor asks a shorter struct, and keeps the defaults.
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, mode)) {
    if (options->mode < WEB0_PL_MODE_NORMAL ||
        options->mode > WEB0_PL_MODE_FULLSCREEN) {
      return WEB0_PL_ERR_ARG;
    }
    op.mode = options->mode;
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, min_width)) {
    op.limit = HostRect{options->min_width, options->min_height,
                        options->max_width, options->max_height};
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, x)) {
    op.origin = HostRect{options->x, options->y, 0, 0};
    op.origin_have = options->center == 0;
    op.center = options->center != 0;
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, title)) {
    op.window_title = TextOfSpan(options->title);
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, background)) {
    op.background = options->background;
    op.background_have = options->has_background != 0;
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, skip_taskbar)) {
    op.skip_taskbar = options->skip_taskbar != 0;
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, show)) {
    op.show = options->show != 0;
  }
  if (options->struct_size >=
      WEB0_PL_FIELD_END(web0_pl_window_options_t, parent)) {
    op.parent = options->parent;
  }
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowClose(web0_pl_env_t env,
                             const web0_pl_caller_t* caller,
                             int64_t window_id,
                             const web0_pl_call_t* call,
                             web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kClose;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowShow(web0_pl_env_t env,
                            const web0_pl_caller_t* caller,
                            int64_t window_id,
                            const web0_pl_call_t* call,
                            web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kShow;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

// The window operations of 1303. What a call answers rides in the result:
// the text a title_get asks for is the message of it, borrowed for the take.
web0_pl_status_t WindowTitleGet(web0_pl_env_t env,
                                const web0_pl_caller_t* caller,
                                int64_t window_id,
                                const web0_pl_call_t* call,
                                web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kTitleGet;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowTitleSet(web0_pl_env_t env,
                                const web0_pl_caller_t* caller,
                                int64_t window_id,
                                web0_pl_str_t title,
                                const web0_pl_call_t* call,
                                web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kTitleSet;
  op.window_id = window_id;
  op.title = TextOfSpan(title);
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowFocus(web0_pl_env_t env,
                             const web0_pl_caller_t* caller,
                             int64_t window_id,
                             const web0_pl_call_t* call,
                             web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kFocus;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowMinimize(web0_pl_env_t env,
                                const web0_pl_caller_t* caller,
                                int64_t window_id,
                                const web0_pl_call_t* call,
                                web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kMinimize;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowMaximize(web0_pl_env_t env,
                                const web0_pl_caller_t* caller,
                                int64_t window_id,
                                const web0_pl_call_t* call,
                                web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kMaximize;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowRestore(web0_pl_env_t env,
                               const web0_pl_caller_t* caller,
                               int64_t window_id,
                               const web0_pl_call_t* call,
                               web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kRestore;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowSet(web0_pl_env_t env,
                           const web0_pl_caller_t* caller,
                           int64_t window_id,
                           const web0_pl_rect_t* bounds,
                           const web0_pl_str_t* title,
                           uint32_t shape,
                           uint32_t shape_have,
                           const web0_pl_call_t* call,
                           web0_pl_call_token_t* out_token) {
  if (!ShapeBitsKnown(shape, shape_have)) {
    return WEB0_PL_ERR_ARG;
  }
  WindowOp op;
  op.kind = WindowOpKind::kSet;
  op.window_id = window_id;
  op.shape = shape;
  op.shape_have = shape_have;
  if (bounds) {
    op.bounds = HostRect{bounds->x, bounds->y, bounds->width, bounds->height};
    op.bounds_have = true;
  }
  if (title && title->data) {
    op.title = TextOfSpan(*title);
  }
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowHide(web0_pl_env_t env,
                            const web0_pl_caller_t* caller,
                            int64_t window_id,
                            const web0_pl_call_t* call,
                            web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kHide;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowBoundsGet(web0_pl_env_t env,
                                 const web0_pl_caller_t* caller,
                                 int64_t window_id,
                                 const web0_pl_call_t* call,
                                 web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kBoundsGet;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowBoundsSet(web0_pl_env_t env,
                                 const web0_pl_caller_t* caller,
                                 int64_t window_id,
                                 const web0_pl_rect_t* bounds,
                                 const web0_pl_call_t* call,
                                 web0_pl_call_token_t* out_token) {
  if (!bounds) {
    return WEB0_PL_ERR_ARG;
  }
  WindowOp op;
  op.kind = WindowOpKind::kBoundsSet;
  op.window_id = window_id;
  op.bounds = HostRect{bounds->x, bounds->y, bounds->width, bounds->height};
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowMove(web0_pl_env_t env,
                            const web0_pl_caller_t* caller,
                            int64_t window_id,
                            int32_t x,
                            int32_t y,
                            const web0_pl_call_t* call,
                            web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kMove;
  op.window_id = window_id;
  op.bounds.x = x;
  op.bounds.y = y;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowDrag(web0_pl_env_t env,
                            const web0_pl_caller_t* caller,
                            int64_t window_id,
                            const web0_pl_call_t* call,
                            web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kDrag;
  op.window_id = window_id;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowIgnoreMouse(web0_pl_env_t env,
                                   const web0_pl_caller_t* caller,
                                   int64_t window_id,
                                   int32_t ignore,
                                   int32_t forward,
                                   const web0_pl_call_t* call,
                                   web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kIgnoreMouse;
  op.window_id = window_id;
  op.ignore_mouse = ignore != 0;
  op.forward_mouse = forward != 0;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowShapeSet(web0_pl_env_t env,
                                const web0_pl_caller_t* caller,
                                int64_t window_id,
                                uint32_t shape,
                                uint32_t shape_have,
                                const web0_pl_call_t* call,
                                web0_pl_call_token_t* out_token) {
  WindowOp op;
  op.kind = WindowOpKind::kShapeSet;
  op.window_id = window_id;
  op.shape = shape;
  op.shape_have = shape_have;
  return StartWindowOp(env, caller, std::move(op), call, out_token);
}

web0_pl_status_t WindowOn(web0_pl_env_t env,
                          const web0_pl_caller_t* caller,
                          int64_t window_id,
                          uint32_t kind_mask,
                          web0_pl_event_cb_t cb,
                          void* data,
                          web0_pl_drop_t drop,
                          const web0_pl_call_t* call,
                          uint64_t* out_subscription,
                          web0_pl_call_token_t* out_token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out_subscription || !cb) {
    return WEB0_PL_ERR_ARG;
  }
  if (!CallerStructOkay(caller)) {
    return WEB0_PL_ERR_ABI;
  }
  // The subscription answers at once: no token names a call of this group.
  if (out_token) {
    *out_token = 0;
  }
  std::ignore = call;
  HostEventCallback entry;
  entry.data = data;
  entry.call = cb;
  entry.drop = drop;
  return HostService::Get().Subscribe(self->host_id(), window_id, kind_mask,
                                      entry, out_subscription);
}

web0_pl_status_t WindowOff(web0_pl_env_t env,
                           const web0_pl_caller_t* caller,
                           uint64_t subscription) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!CallerStructOkay(caller)) {
    return WEB0_PL_ERR_ABI;
  }
  HostService::Get().Unsubscribe(self->host_id(), subscription);
  return WEB0_PL_OK;
}

web0_pl_status_t UiPost(web0_pl_env_t env,
                        const web0_pl_caller_t* caller,
                        const web0_pl_ui_task_t* task,
                        const web0_pl_call_t* call,
                        web0_pl_call_token_t* out_token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!task || !out_token) {
    return WEB0_PL_ERR_ARG;
  }
  if (!CallerStructOkay(caller) || !CallStructOkay(call)) {
    return WEB0_PL_ERR_ABI;
  }
  return HostService::Get().PostUiTask(self->host_id(), *task, call, out_token);
}

web0_pl_status_t CallTake(web0_pl_env_t env,
                          web0_pl_call_token_t token,
                          web0_pl_result_t* out) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  if (!ResultStructOkay(out)) {
    return WEB0_PL_ERR_ABI;
  }
  HostResult result;
  const web0_pl_status_t status =
      HostService::Get().TakeCall(self->host_id(), token, &result);
  if (status != WEB0_PL_OK) {
    return status;
  }
  // `message` is borrowed for this call: the thread keeps the bytes the plugin
  // reads after the entry returns.
  static thread_local std::string message;
  message = std::move(result.message);
  const uint32_t size = std::min(
      out->struct_size, static_cast<uint32_t>(sizeof(web0_pl_result_t)));
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = size;
  out->status = result.status;
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, code)) {
    out->code = result.code;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, window_id)) {
    out->window_id = result.window_id;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, generation)) {
    out->generation = result.generation;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, cap)) {
    out->cap = result.cap;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, subscription)) {
    out->subscription = result.subscription;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, state)) {
    out->state.bounds = {result.state.bounds.x, result.state.bounds.y,
                         result.state.bounds.width, result.state.bounds.height};
    out->state.show = result.state.show;
    out->state.on_top = result.state.on_top;
    out->state.focused = result.state.focused;
  }
  if (size >= WEB0_PL_FIELD_END(web0_pl_result_t, message)) {
    out->message = web0_pl_str_t{message.c_str(), message.size()};
  }
  return WEB0_PL_OK;
}

void CallCancel(web0_pl_env_t env, web0_pl_call_token_t token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return;
  }
  HostService::Get().CancelCall(self->host_id(), token);
}

// The callbacks and the channels (0308).

web0_pl_status_t ValueCall(web0_pl_env_t env,
                           const web0_pl_slot_t* fn,
                           const web0_pl_slot_t* recv,
                           const web0_pl_slot_t* arg_li,
                           uint32_t argc,
                           web0_pl_tag_t ret_tag,
                           web0_pl_slot_t* ret,
                           web0_pl_str_t* thrown_message) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !fn || !ret ||
      (argc != 0 && !arg_li) || argc > WEB0_PL_MAX_ARGS) {
    return WEB0_PL_ERR_ARG;
  }
  // The answer of a function of the page is a value a slot of an argument
  // takes: a wrapper, a borrow of the bytes and a future are made by the host,
  // not read from a slot. A tag past the ones of the ABI is no answer either.
  if (ret_tag < WEB0_PL_TAG_NONE || ret_tag > WEB0_PL_TAG_FN ||
      ret_tag == WEB0_PL_TAG_RES || ret_tag == WEB0_PL_TAG_BUF_MUT ||
      ret_tag == WEB0_PL_TAG_FUTURE) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Isolate* isolate = self->isolate();
  v8::Local<v8::Value> callee;
  if (!ValueFromSlot(env, *fn).ToLocal(&callee)) {
    return WEB0_PL_ERR_ARG;
  }
  if (!callee->IsFunction()) {
    ThrowType(isolate,
              WantText(Place::Return().text(), "function", TypeName(callee)));
    return WEB0_PL_THROW;
  }
  // A null `recv` is undefined, and so is an empty slot: the call of a plain
  // function.
  v8::Local<v8::Value> receiver = v8::Undefined(isolate);
  if (recv && recv->tag != WEB0_PL_TAG_NONE) {
    if (!ValueFromSlot(env, *recv).ToLocal(&receiver)) {
      return WEB0_PL_ERR_ARG;
    }
  }
  // The arguments of the call, on the stack: the ABI bounds them.
  std::array<v8::Local<v8::Value>, WEB0_PL_MAX_ARGS> arg_word_li;
  for (uint32_t at = 0; at < argc; ++at) {
    // The bytes of a WEB0_PL_TAG_BUF argument are copied into a value of the
    // call: the plugin may free its own before the function runs.
    if (!ValueFromSlot(env, arg_li[at]).ToLocal(&arg_word_li[at])) {
      return WEB0_PL_ERR_ARG;
    }
  }
  v8::Local<v8::Context> context = self->context();
  if (context.IsEmpty()) {
    return WEB0_PL_ERR_STATE;
  }
  v8::Local<v8::Value> result;
  bool called = true;
  bool caught = false;
  {
    v8::TryCatch try_catch(isolate);
    {
      v8::MicrotasksScope microtasks(context,
                                     v8::MicrotasksScope::kDoNotRunMicrotasks);
      called =
          callee.As<v8::Function>()
              ->Call(context, receiver, argc,
                     arg_word_li.data())
              .ToLocal(&result);
    }
    // The call ran arbitrary JavaScript: a callback may close the context, and
    // nothing of it is touched from here on.
    if (self->is_closed() || !isolate->IsCurrent()) {
      return WEB0_PL_ERR_STATE;
    }
    caught = try_catch.HasCaught();
    if (caught) {
      // The text of the exception, where the plugin asks for it: the bytes stay
      // in the list of the call, and an exception without one leaves the slot
      // empty. The exception itself is left pending on the env, where the entry
      // of the plugin returns WEB0_PL_THROW next.
      if (thrown_message) {
        *thrown_message = web0_pl_str_t{nullptr, 0};
        v8::Local<v8::Value> text_value = try_catch.Exception();
        const v8::Local<v8::Message> message = try_catch.Message();
        if (!message.IsEmpty()) {
          const v8::Local<v8::String> of_message = message->Get();
          if (!of_message.IsEmpty()) {
            text_value = of_message;
          }
        }
        if (!text_value.IsEmpty() && text_value->IsString()) {
          auto text =
              std::make_unique<v8::String::Utf8Value>(isolate, text_value);
          if (**text) {
            *thrown_message =
                web0_pl_str_t{**text, static_cast<size_t>(text->length())};
            self->text_li().push_back(std::move(text));
          }
        }
      }
      try_catch.ReThrow();
    }
  }
  if (caught) {
    return WEB0_PL_THROW;
  }
  if (!called) {
    // V8 answered no value and threw nothing: the call failed, and the plugin
    // hears of it as an exception of the page. The throw is made here, past the
    // catch, so it reaches the call of the plugin.
    ThrowPlain(isolate, "the call of the function failed");
    return WEB0_PL_THROW;
  }
  // Undefined and null are the empty slot of an answer.
  if (result.IsEmpty() || result->IsNullOrUndefined()) {
    *ret = NoneSlot();
    return WEB0_PL_OK;
  }
  if (!SlotFromValue(env, result, ret_tag, Place::Return(), ret)) {
    return WEB0_PL_THROW;
  }
  return WEB0_PL_OK;
}

// The descriptor of a channel call: one that carries the run and the drop of
// this ABI, and no other.
bool ChannelDescOkay(const web0_pl_channel_desc_t* desc) {
  return desc &&
         WEB0_PL_ABI_MAJOR(desc->abi_version) ==
             WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) &&
         desc->struct_size >= WEB0_PL_FIELD_END(web0_pl_channel_desc_t, drop) &&
         desc->run && desc->drop;
}

web0_pl_status_t ChannelNew(web0_pl_env_t env,
                            const web0_pl_slot_t* fn,
                            uint64_t* out_id) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !fn || !out_id) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> value;
  if (!ValueFromSlot(env, *fn).ToLocal(&value)) {
    return WEB0_PL_ERR_ARG;
  }
  if (!value->IsFunction()) {
    ThrowType(self->isolate(),
              WantText("the channel", "function", TypeName(value)));
    return WEB0_PL_THROW;
  }
  // The host keeps the function as a global of the context, and runs the calls
  // of the channel on its sequence (0308).
  v8::Global<v8::Function> global(self->isolate(), value.As<v8::Function>());
  const uint64_t id =
      self->channel().Add(std::move(global), self->runner());
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *out_id = id;
  return WEB0_PL_OK;
}

web0_pl_status_t ChannelCall(uint64_t id,
                             const web0_pl_channel_desc_t* desc,
                             web0_pl_waker_t waker) {
  if (!ChannelDescOkay(desc)) {
    return WEB0_PL_ERR_ARG;
  }
  return PostChannel(id, *desc, waker);
}

web0_pl_status_t ChannelEmit(uint64_t id,
                             const web0_pl_channel_desc_t* desc) {
  if (!ChannelDescOkay(desc)) {
    return WEB0_PL_ERR_ARG;
  }
  const web0_pl_waker_t no_waker = {0, nullptr};
  return PostChannel(id, *desc, no_waker);
}

void ChannelDrop(uint64_t id) {
  DropChannel(id);
}

web0_pl_status_t AddMethod(const web0_pl_host_t* /* host */,
                           const void* type_id,
                           const web0_pl_fn_desc_t* desc) {
  return PluginHost::Get().RegisterMethod(type_id, desc);
}

web0_pl_status_t AddFn(const web0_pl_host_t* /* host */,
                       const web0_pl_fn_desc_t* desc) {
  return PluginHost::Get().RegisterFn(desc);
}
web0_pl_status_t AddObj(const web0_pl_host_t* /* host */,
                        const web0_pl_obj_desc_t* desc) {
  return PluginHost::Get().RegisterObj(desc);
}

}  // namespace

Place Place::Argument(const PluginFunction& fn, uint32_t at) {
  Place place;
  place.kind_ = Kind::kArgument;
  place.fn_ = &fn;
  place.id_ = at;
  return place;
}

Place Place::Property(uint32_t key) {
  Place place;
  place.kind_ = Kind::kProperty;
  place.id_ = key;
  return place;
}

Place Place::Element(uint32_t at) {
  Place place;
  place.kind_ = Kind::kElement;
  place.id_ = at;
  return place;
}

Place Place::Return() {
  Place place;
  place.kind_ = Kind::kReturn;
  return place;
}

std::string Place::text() const {
  switch (kind_) {
    case Kind::kArgument: {
      std::string text(fn_->name);
      text.append(": the argument ");
      if (id_ < fn_->arg_name_li.size() && !fn_->arg_name_li[id_].empty()) {
        text.push_back('"');
        text.append(fn_->arg_name_li[id_]);
        text.push_back('"');
      } else {
        text.append(std::to_string(id_));
      }
      return text;
    }
    case Kind::kProperty:
      return "the property \"" + KeyText(id_) + "\"";
    case Kind::kElement:
      return "the element " + std::to_string(id_);
    case Kind::kReturn:
      return "the value of the call";
  }
  return std::string();
}

// The word of a handle as the ABI carries it: the internal representation of
// the local handle of this build, whatever the build makes it. A handle is
// one machine word, so the word goes back into a handle as it came.
web0_pl_value_t ValueWord(v8::Local<v8::Value> value) {
  static_assert(sizeof(v8::Local<v8::Value>) == sizeof(web0_pl_value_t));
  return static_cast<web0_pl_value_t>(reinterpret_cast<uintptr_t>(
      v8::internal::ValueHelper::ValueAsRepr(*value)));
}

bool SlotFromValue(web0_pl_env_t env,
                   v8::Local<v8::Value> value,
                   web0_pl_tag_t tag,
                   const Place& place,
                   web0_pl_slot_t* slot) {
  PluginContext* self = EnvContext(env);
  if (!self || !slot) {
    return false;
  }
  v8::Isolate* isolate = self->isolate();
  v8::Local<v8::Context> context = self->context();
  slot->tag = WEB0_PL_TAG_NONE;
  slot->u = web0_pl_slot_u{};
  if (tag == WEB0_PL_TAG_NONE) {
    return true;
  }
  if (tag == WEB0_PL_TAG_FUTURE) {
    return false;
  }
  // An argument left out, null and undefined all leave the slot empty; the
  // plugin reads the tag and answers for an Option or refuses a value.
  if (value.IsEmpty() || value->IsNullOrUndefined()) {
    return true;
  }
  switch (tag) {
    case WEB0_PL_TAG_BOOL:
      if (!value->IsBoolean()) {
        return ThrowType(isolate, WantText(place.text(), "boolean", TypeName(value)));
      }
      slot->tag = tag;
      slot->u.b = value->IsTrue() ? 1 : 0;
      return true;
    case WEB0_PL_TAG_I32: {
      if (!value->IsNumber()) {
        return ThrowType(isolate, WantText(place.text(), "number", TypeName(value)));
      }
      double number = 0;
      if (!value->NumberValue(context).To(&number)) {
        return false;
      }
      if (!IsIntegral(number)) {
        return ThrowType(isolate, WantText(place.text(), "integer", "number"));
      }
      if (number < std::numeric_limits<int32_t>::min() ||
          number > std::numeric_limits<int32_t>::max()) {
        return ThrowRange(isolate, RangeText(place.text(), "i32"));
      }
      slot->tag = tag;
      slot->u.i32 = static_cast<int32_t>(number);
      return true;
    }
    case WEB0_PL_TAG_U32: {
      if (!value->IsNumber()) {
        return ThrowType(isolate, WantText(place.text(), "number", TypeName(value)));
      }
      double number = 0;
      if (!value->NumberValue(context).To(&number)) {
        return false;
      }
      if (!IsIntegral(number)) {
        return ThrowType(isolate, WantText(place.text(), "integer", "number"));
      }
      if (number < 0 || number > std::numeric_limits<uint32_t>::max()) {
        return ThrowRange(isolate, RangeText(place.text(), "u32"));
      }
      slot->tag = tag;
      slot->u.u32 = static_cast<uint32_t>(number);
      return true;
    }
    case WEB0_PL_TAG_I64: {
      if (value->IsBigInt()) {
        bool lossless = false;
        int64_t integer = value.As<v8::BigInt>()->Int64Value(&lossless);
        if (!lossless) {
          return ThrowRange(isolate, RangeText(place.text(), "i64"));
        }
        slot->tag = tag;
        slot->u.i64 = integer;
        return true;
      }
      if (!value->IsNumber()) {
        return ThrowType(isolate, WantText(place.text(), "number", TypeName(value)));
      }
      double number = 0;
      if (!value->NumberValue(context).To(&number)) {
        return false;
      }
      if (!IsIntegral(number)) {
        return ThrowType(isolate, WantText(place.text(), "integer", "number"));
      }
      if (number < -kMaxSafeInteger || number > kMaxSafeInteger) {
        return ThrowRange(isolate, RangeText(place.text(), "i64"));
      }
      slot->tag = tag;
      slot->u.i64 = static_cast<int64_t>(number);
      return true;
    }
    case WEB0_PL_TAG_U64: {
      if (value->IsBigInt()) {
        bool lossless = false;
        uint64_t integer = value.As<v8::BigInt>()->Uint64Value(&lossless);
        if (!lossless) {
          return ThrowRange(isolate, RangeText(place.text(), "u64"));
        }
        slot->tag = tag;
        slot->u.u64 = integer;
        return true;
      }
      if (!value->IsNumber()) {
        return ThrowType(isolate, WantText(place.text(), "number", TypeName(value)));
      }
      double number = 0;
      if (!value->NumberValue(context).To(&number)) {
        return false;
      }
      if (!IsIntegral(number)) {
        return ThrowType(isolate, WantText(place.text(), "integer", "number"));
      }
      if (number < 0 || number > kMaxSafeInteger) {
        return ThrowRange(isolate, RangeText(place.text(), "u64"));
      }
      slot->tag = tag;
      slot->u.u64 = static_cast<uint64_t>(number);
      return true;
    }
    case WEB0_PL_TAG_F64: {
      if (!value->IsNumber()) {
        return ThrowType(isolate, WantText(place.text(), "number", TypeName(value)));
      }
      double number = 0;
      if (!value->NumberValue(context).To(&number)) {
        return false;
      }
      slot->tag = tag;
      slot->u.f64 = number;
      return true;
    }
    case WEB0_PL_TAG_STR: {
      if (!value->IsString()) {
        return ThrowType(isolate, WantText(place.text(), "string", TypeName(value)));
      }
      auto text = std::make_unique<v8::String::Utf8Value>(isolate, value);
      if (!**text) {
        return false;
      }
      slot->tag = tag;
      slot->u.str = web0_pl_str_t{**text, static_cast<size_t>(text->length())};
      self->text_li().push_back(std::move(text));
      return true;
    }
    case WEB0_PL_TAG_BUF:
    case WEB0_PL_TAG_BUF_MUT: {
      BufferBytes bytes;
      const bool writable = tag == WEB0_PL_TAG_BUF_MUT;
      if (!BytesOf(value, writable, &bytes)) {
        return ThrowType(isolate, WantText(place.text(), "buffer", TypeName(value)));
      }
      // The borrows of one backing store in one call: shared any number of
      // times, exclusive alone. A reentry that takes the same bytes another way
      // would be two aliases of one memory, so the host refuses it.
      if (!self->buffer().Borrow(bytes.store.get(), writable)) {
        isolate->ThrowException(v8::Exception::TypeError(StringOf(
            isolate, writable ? "the buffer is borrowed by this call"
                              : "the buffer is borrowed for writing by this call")));
        return false;
      }
      slot->tag = tag;
      slot->u.buf = web0_pl_buf_t{DataOf(bytes), bytes.len};
      // The store lives until the call ends, whatever JS does with the buffer
      // in between.
      self->buf_li().push_back(std::move(bytes.store));
      return true;
    }
    case WEB0_PL_TAG_PTR:
      if (value->IsExternal()) {
        slot->tag = tag;
        slot->u.ptr =
            value.As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault);
        return true;
      }
      return ThrowType(isolate, WantText(place.text(), "resource", TypeName(value)));
    case WEB0_PL_TAG_RES: {
      // The wrapper of a resource of this context: the entry names its slot,
      // and the type is checked where the plugin borrows or takes the value.
      HandleSlot* handle = self->handle().SlotOf(value);
      if (!handle || handle->kind != HandleSlot::Kind::kResource) {
        return ThrowType(isolate,
                         WantText(place.text(), "resource", TypeName(value)));
      }
      slot->tag = tag;
      slot->u.val = ValueWord(value);
      return true;
    }
    case WEB0_PL_TAG_FN: {
      // A function the page handed over: the slot holds the word of the value,
      // and a call of it goes through `value_call` (0308).
      if (!value->IsFunction()) {
        return ThrowType(
            isolate, WantText(place.text(), "function", TypeName(value)));
      }
      slot->tag = tag;
      slot->u.val = ValueWord(value);
      return true;
    }
    case WEB0_PL_TAG_VALUE:
      slot->tag = tag;
      slot->u.val = ValueWord(value);
      return true;
    case WEB0_PL_TAG_NONE:
    case WEB0_PL_TAG_FUTURE:
      return false;
  }
  return false;
}

v8::MaybeLocal<v8::Value> ValueFromSlot(web0_pl_env_t env,
                                        const web0_pl_slot_t& slot) {
  PluginContext* self = EnvContext(env);
  if (!self) {
    return v8::MaybeLocal<v8::Value>();
  }
  v8::Isolate* isolate = self->isolate();
  switch (slot.tag) {
    case WEB0_PL_TAG_BOOL:
      return v8::Boolean::New(isolate, slot.u.b != 0);
    case WEB0_PL_TAG_I32:
      return v8::Integer::New(isolate, slot.u.i32);
    case WEB0_PL_TAG_U32:
      return v8::Integer::NewFromUnsigned(isolate, slot.u.u32);
    case WEB0_PL_TAG_I64:
      // The argument side reads a Number up to the safe integer and a BigInt
      // past it; the answer goes back the same way.
      if (FitsNumber(slot.u.i64)) {
        return v8::Number::New(isolate, static_cast<double>(slot.u.i64));
      }
      return v8::BigInt::New(isolate, slot.u.i64);
    case WEB0_PL_TAG_U64:
      if (FitsUnsignedInteger(slot.u.u64)) {
        return v8::Number::New(isolate, static_cast<double>(slot.u.u64));
      }
      return v8::BigInt::NewFromUnsigned(isolate, slot.u.u64);
    case WEB0_PL_TAG_F64:
      return v8::Number::New(isolate, slot.u.f64);
    case WEB0_PL_TAG_STR: {
      // A length past what the V8 API takes, or bytes without a pointer, are no
      // string of the plugin.
      if ((!slot.u.str.data && slot.u.str.len != 0) ||
          slot.u.str.len > kMaxTextLen) {
        return v8::MaybeLocal<v8::Value>();
      }
      return v8::String::NewFromUtf8(
          isolate, slot.u.str.data ? slot.u.str.data : "",
          v8::NewStringType::kNormal, static_cast<int>(slot.u.str.len));
    }
    case WEB0_PL_TAG_BUF: {
      if (!slot.u.buf.data && slot.u.buf.len != 0) {
        return v8::MaybeLocal<v8::Value>();
      }
      v8::Local<v8::ArrayBuffer> buffer =
          v8::ArrayBuffer::New(isolate, slot.u.buf.len);
      if (slot.u.buf.len != 0) {
        UNSAFE_BUFFERS(
            std::memcpy(buffer->Data(), slot.u.buf.data, slot.u.buf.len));
      }
      return buffer;
    }
    case WEB0_PL_TAG_PTR:
      return slot.u.ptr ? v8::External::New(isolate, slot.u.ptr,
                                            v8::kExternalPointerTypeTagDefault)
                        : v8::Null(isolate).As<v8::Value>();
    case WEB0_PL_TAG_RES:
      // The slot of an argument holds the word of the wrapper of the call
      // (0304), as a value does: `keep` and `attach` take the wrapper of a
      // resource an entry borrows, which is how a call keeps it to its end. A
      // resource the plugin made goes back to JS through `own_new` alone.
      [[fallthrough]];
    case WEB0_PL_TAG_VALUE: {
      if (slot.u.val == 0) {
        return v8::Undefined(isolate);
      }
      v8::Local<v8::Value> value = LocalOfWord(slot.u.val);
      if (value.IsEmpty()) {
        return v8::Undefined(isolate);
      }
      return value;
    }
    case WEB0_PL_TAG_FN: {
      // The function the page handed over, as the word of the call that kept
      // it. A word that names nothing is undefined, and `value_call` refuses
      // it as no function.
      if (slot.u.val == 0) {
        return v8::Undefined(isolate);
      }
      v8::Local<v8::Value> value = LocalOfWord(slot.u.val);
      if (value.IsEmpty()) {
        return v8::Undefined(isolate);
      }
      return value;
    }
    case WEB0_PL_TAG_NONE:
      // A function that returns nothing answers undefined.
      return v8::Undefined(isolate);
    case WEB0_PL_TAG_BUF_MUT:
    case WEB0_PL_TAG_FUTURE:
      // A borrow of the bytes of JS is no value to answer with, and a future
      // is polled, not read.
      return v8::MaybeLocal<v8::Value>();
  }
  return v8::MaybeLocal<v8::Value>();
}

const web0_pl_host_t* PluginHostTable() {
  // Designated: a field the header moved, or one the table leaves out, is a
  // compile error, not a table that is silently off by one entry.
  static const web0_pl_host_t table = {
      .abi_version = WEB0_PL_ABI_VERSION,
      .struct_size = sizeof(web0_pl_host_t),
      .add_fn = &AddFn,
      .add_obj = &AddObj,
      .key_intern = &KeyIntern,
      .obj_new = &ObjNew,
      .obj_get = &ObjGet,
      .obj_set = &ObjSet,
      .arr_new = &ArrNew,
      .arr_get = &ArrGet,
      .arr_set = &ArrSet,
      .throw_error = &ThrowError,
      .own_new = &OwnNew,
      .own_take = &OwnTake,
      .borrow = &BorrowAt,
      .attach = &Attach,
      .attached = &Attached,
      .keep = &Keep,
      .kept = &Kept,
      .drop_keep = &DropKeep,
      .weak_ref = &WeakRef,
      .weak_get = &WeakGet,
      .drop_weak = &DropWeak,
      .create_fn = &CreateFn,
      .buf_alloc = &BufAlloc,
      .buf_commit = &BufCommit,
      .buf_abort = &BufAbort,
      .buf_new = &BufNew,
      .buf_pin = &BufPin,
      .buf_unpin = &BufUnpin,
      .buf_live = &BufLive,
      .buf_live_release = &BufLiveRelease,
      .buf_live_alive = &BufLiveAlive,
      .spawn_blocking = &SpawnBlocking,
      .caller_get = &CallerGet,
      .window_cap = &WindowCap,
      .window_create = &WindowCreate,
      .window_close = &WindowClose,
      .window_show = &WindowShow,
      .window_hide = &WindowHide,
      .window_bounds_get = &WindowBoundsGet,
      .window_bounds_set = &WindowBoundsSet,
      .window_move = &WindowMove,
      .window_drag = &WindowDrag,
      .window_ignore_mouse = &WindowIgnoreMouse,
      .window_shape_set = &WindowShapeSet,
      .window_on = &WindowOn,
      .window_off = &WindowOff,
      .ui_post = &UiPost,
      .call_take = &CallTake,
      .call_cancel = &CallCancel,
      .value_call = &ValueCall,
      .channel_new = &ChannelNew,
      .channel_call = &ChannelCall,
      .channel_emit = &ChannelEmit,
      .channel_drop = &ChannelDrop,
      .add_method = &AddMethod,
      // The window operations of 1303. A table that ends before them
      // answers WEB0_PL_ERR_ABI to every one of them, and the groups above
      // work as they did.
      .window_title_get = &WindowTitleGet,
      .window_title_set = &WindowTitleSet,
      .window_focus = &WindowFocus,
      .window_minimize = &WindowMinimize,
      .window_maximize = &WindowMaximize,
      .window_restore = &WindowRestore,
      .window_set = &WindowSet,
      // The fast call of 0307: the env of the context of the isolate of a
      // fast call. The reads of it touch no handle and no heap of V8.
      .fast_env_of = &FastEnvOf,
    };
  return &table;
}

}  // namespace web0
