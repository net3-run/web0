#ifndef WEB0_PLUGIN_V8_UTIL_H_
#define WEB0_PLUGIN_V8_UTIL_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "v8/include/v8-function-callback.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/status.h"

// The text and number readers the plugin side of the client shares (0311).
// Every error of the layer is in status.h; nothing here throws but
// `SafeSubscriptionId`, whose refusal is the one of a reader.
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

// The text of a V8 value, empty where it is not a string.
inline std::string TextOf(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value text(isolate, value);
  return std::string(TextOf(*text, text.length()));
}

// The text of the arguments of a call, as one line.
inline std::string TextOf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::string text;
  for (int at = 0; at < info.Length(); ++at) {
    if (at != 0) {
      text += ' ';
    }
    text += TextOf(isolate, info[at]);
  }
  return text;
}

// The id of a subscription an `off` names: a number, finite, integral, in the
// range of the safe integers of JavaScript. A negative one, a NaN and one
// past the range are a TypeError, never a wrapped word of a table.
inline bool SafeSubscriptionId(v8::Isolate* isolate,
                               v8::Local<v8::Value> value,
                               uint64_t* out) {
  constexpr double kMaxId = static_cast<double>((uint64_t{1} << 53) - 1);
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

}  // namespace web0

#endif  // WEB0_PLUGIN_V8_UTIL_H_
