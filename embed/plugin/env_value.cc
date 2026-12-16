#include "web0/plugin/plugin_env.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/compiler_specific.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/buffer.h"
#include "web0/plugin/handle.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

namespace {

// The keys of the process: a text interned once keeps its id everywhere. The
// text is copied once into a page of the table, whose entries never move, and
// the map reads it where it lies: a lookup of the text of an id is an index,
// and neither a hit nor a miss copies a byte.
constexpr size_t kKeyPageBytes = 64 * 1024;

// The bytes of one key and where they lie.
struct KeySpan {
  const char* data;
  size_t len;
};

struct KeyTable {
  base::Lock lock;
  absl::flat_hash_map<std::string_view, uint32_t> id_of;
  std::deque<std::array<char, kKeyPageBytes>> page_li;
  // The text of each key, by `id - 1`.
  std::vector<KeySpan> text_li;
  // The bytes committed in the last page.
  size_t used = kKeyPageBytes;
};

KeyTable& Keys() {
  static base::NoDestructor<KeyTable> table;
  return *table;
}

}  // namespace

// The keys of the process (1805): the text of each id lives in the pages of
// the table, and a context makes the string of an id once.
uint32_t InternKey(std::string_view text) {
  KeyTable& keys = Keys();
  base::AutoLock lock(keys.lock);
  if (const auto at = keys.id_of.find(text); at != keys.id_of.end()) {
    return at->second;
  }
  // A key is a name of a property, never a page of text: one past the page
  // names no key.
  if (text.size() > kKeyPageBytes) {
    return 0;
  }
  if (keys.page_li.empty() || keys.used + text.size() > kKeyPageBytes) {
    keys.page_li.emplace_back();
    keys.used = 0;
  }
  char* const at = UNSAFE_BUFFERS(keys.page_li.back().data() + keys.used);
  UNSAFE_BUFFERS(std::memcpy(at, text.data(), text.size()));
  keys.used += text.size();
  // 0 is not a key.
  const auto id = static_cast<uint32_t>(keys.text_li.size()) + 1;
  keys.id_of.emplace(std::string_view(at, text.size()), id);
  keys.text_li.push_back(KeySpan{at, text.size()});
  return id;
}

v8::MaybeLocal<v8::String> KeyOf(PluginContext* self, uint32_t id) {
  if (id == 0) {
    return v8::MaybeLocal<v8::String>();
  }
  v8::Isolate* isolate = self->isolate();
  std::vector<v8::Global<v8::String>>& cache = self->key_li();
  if (id <= cache.size() && !cache[id - 1].IsEmpty()) {
    return cache[id - 1].Get(isolate);
  }
  const std::string_view text = KeyText(id);
  if (text.empty()) {
    return v8::MaybeLocal<v8::String>();
  }
  v8::Local<v8::String> key;
  if (!v8::String::NewFromUtf8(isolate, text.data(), v8::NewStringType::kNormal,
                               static_cast<int>(text.size()))
           .ToLocal(&key)) {
    return v8::MaybeLocal<v8::String>();
  }
  if (cache.size() < id) {
    cache.resize(id);
  }
  cache[id - 1].Reset(isolate, key);
  return key;
}

// The text of a key of the process, empty where the id is not one. The bytes
// stay where the table put them for the life of the process.
std::string_view KeyText(uint32_t id) {
  KeyTable& keys = Keys();
  base::AutoLock lock(keys.lock);
  if (id == 0 || id > keys.text_li.size()) {
    return std::string_view();
  }
  const KeySpan span = keys.text_li[id - 1];
  return std::string_view(span.data, span.len);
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
    case Kind::kProperty: {
      std::string text("the property \"");
      text.append(KeyText(id_));
      text.push_back('"');
      return text;
    }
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
      const std::string_view text =
          self->text().Add(isolate, value.As<v8::String>());
          slot->tag = tag;
      slot->u.str = web0_pl_str_t{text.data(), text.size()};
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

}  // namespace web0
