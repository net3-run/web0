#ifndef WEB0_PLUGIN_V8_UTIL_H_
#define WEB0_PLUGIN_V8_UTIL_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "v8/include/v8-exception.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-primitive.h"
#include "web0/include/web0_plugin.h"

// The string and exception helpers the plugin side of the client shares
// (0311). They are inline: a header alone, no object of their own.
namespace web0 {

// The bytes of a text cross as a length the V8 API takes as an int: a longer
// one is cut, and a null pointer with bytes is no text.
inline constexpr size_t kMaxTextLen =
    static_cast<size_t>(std::numeric_limits<int>::max());

inline std::string_view TextOf(const char* data, size_t len) {
  if (!data || len == 0) {
    return std::string_view();
  }
  return std::string_view(data, std::min(len, kMaxTextLen));
}

inline v8::Local<v8::String> StringOf(v8::Isolate* isolate,
                                      std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.empty() ? "" : text.data(),
                                 v8::NewStringType::kNormal,
                                 static_cast<int>(text.size()))
      .ToLocalChecked();
}

inline bool ThrowPlain(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::Error(StringOf(isolate, text)));
  return false;
}

inline bool ThrowType(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::TypeError(StringOf(isolate, text)));
  return false;
}

inline bool ThrowRange(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::RangeError(StringOf(isolate, text)));
  return false;
}

// The id of a subscription an `off` names: a number, finite, integral, in the
// range of the safe integers of JavaScript. A negative one, a NaN and one
// past the range are a TypeError, never a wrapped word of a table.
inline bool SafeSubscriptionId(v8::Isolate* isolate,
                               v8::Local<v8::Value> value,
                               uint64_t* out) {
  constexpr double kMaxId =
      static_cast<double>((uint64_t{1} << 53) - 1);
  if (!value->IsNumber()) {
    return ThrowType(isolate, "off takes the id of a subscription");
  }
  const double number = value.As<v8::Number>()->Value();
  if (!std::isfinite(number) || number < 0 || number > kMaxId ||
      std::trunc(number) != number) {
    return ThrowType(isolate, "off takes the id of a subscription");
  }
  *out = static_cast<uint64_t>(number);
  return true;
}

// The integer an object field carries: a number, finite, integral, and in
// the range of int32. A string, a NaN, an infinity and a fraction are no
// integer, never a quiet zero.
inline bool NumberField(v8::Local<v8::Value> value, int32_t* out) {
  if (!value->IsNumber()) {
    return false;
  }
  const double number = value.As<v8::Number>()->Value();
  if (!std::isfinite(number) || std::trunc(number) != number ||
      number < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
      number > static_cast<double>(std::numeric_limits<int32_t>::max())) {
    return false;
  }
  *out = static_cast<int32_t>(number);
  return true;
}

// The exception a status of an entry means, thrown on the isolate of its
// call; false for OK, and true where an exception went out. `closed` names
// what the closed value of the call is: the closure of a function, or the
// resource of an entry.
inline bool ThrowStatus(v8::Isolate* isolate,
                        web0_pl_status_t status,
                        std::string_view closed) {
  switch (status) {
    case WEB0_PL_OK:
      return false;
    case WEB0_PL_THROW:
      return ThrowPlain(isolate, "the plugin threw");
    case WEB0_PL_ERR_CLOSED:
      return ThrowType(isolate, closed);
    case WEB0_PL_ERR_BORROW:
      return ThrowType(isolate, "the resource is borrowed");
    case WEB0_PL_ERR_ABI:
      return ThrowPlain(isolate, "the plugin and this client do not share an ABI");
    case WEB0_PL_ERR_ARG:
      return ThrowType(isolate,
                       "the plugin was given an argument it does not take");
    default:
      return ThrowPlain(isolate, "the plugin failed: " + std::to_string(status));
  }
}

}  // namespace web0

#endif  // WEB0_PLUGIN_V8_UTIL_H_
