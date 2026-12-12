#ifndef WEB0_PLUGIN_STATUS_H_
#define WEB0_PLUGIN_STATUS_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-primitive.h"
#include "web0/include/web0_plugin.h"

// The one layer of the statuses of the host: the name a page reads of a
// refused call, the default text of the refusal, and every way an exception
// leaves the host (1603, 1303). No other header of the plugin side throws.
namespace web0 {

// The `name` of the error a refused call wears.
inline constexpr const char* StatusName(web0_pl_status_t status) {
  switch (status) {
    case WEB0_PL_ERR_NOT_ALLOWED:
    case WEB0_PL_ERR_ARG:
    case WEB0_PL_ERR_BORROW:
      return "NotAllowed";
    case WEB0_PL_ERR_NO_WINDOW:
    case WEB0_PL_ERR_CLOSED:
      return "NoWindow";
    case WEB0_PL_ERR_UNSUPPORTED:
    case WEB0_PL_ERR_ABI:
      return "Unsupported";
    case WEB0_PL_ERR_STATE:
      return "StateError";
    default:
      return "Error";
  }
}

// What a refusal of `status` says where the caller gives no reason of its
// own.
inline constexpr std::string_view StatusText(web0_pl_status_t status) {
  switch (status) {
    case WEB0_PL_OK:
      return "ok";
    case WEB0_PL_PENDING:
      return "the call is pending";
    case WEB0_PL_THROW:
      return "the plugin threw";
    case WEB0_PL_ERR_CLOSED:
      return "the resource is closed";
    case WEB0_PL_ERR_BORROW:
      return "the resource is borrowed";
    case WEB0_PL_ERR_ABI:
      return "the plugin and this client do not share an ABI";
    case WEB0_PL_ERR_ARG:
      return "the plugin was given an argument it does not take";
    case WEB0_PL_ERR_NOT_ALLOWED:
      return "the call was refused";
    case WEB0_PL_ERR_NO_WINDOW:
      return "there is no such window";
    case WEB0_PL_ERR_UNSUPPORTED:
      return "the platform cannot do that";
    case WEB0_PL_ERR_STATE:
      return "the call is not possible now";
    default:
      return "the plugin failed";
  }
}

// The text of a refusal: `detail` where the caller gave one, the default of
// the status otherwise, with the name in front where the name says more than
// "Error".
inline std::string StatusMessage(web0_pl_status_t status,
                                 std::string_view detail) {
  const std::string_view text = detail.empty() ? StatusText(status) : detail;
  const std::string_view name = StatusName(status);
  if (name == "Error") {
    return std::string(text);
  }
  std::string out;
  out.reserve(name.size() + 2 + text.size());
  out.append(name);
  out.append(": ");
  out.append(text);
  return out;
}

// The string of `text`, for the errors below.
inline v8::Local<v8::String> StatusStringOf(v8::Isolate* isolate,
                                            std::string_view text) {
  return v8::String::NewFromUtf8(isolate, text.empty() ? "" : text.data(),
                                 v8::NewStringType::kNormal,
                                 static_cast<int>(text.size()))
      .ToLocalChecked();
}

// An `Error` that wears `name`, as a page reads it.
inline v8::Local<v8::Value> NamedError(v8::Isolate* isolate,
                                       v8::Local<v8::Context> context,
                                       std::string_view name,
                                       std::string_view text) {
  v8::Local<v8::Value> error =
      v8::Exception::Error(StatusStringOf(isolate, text));
  error.As<v8::Object>()
      ->Set(context, StatusStringOf(isolate, "name"),
            StatusStringOf(isolate, name))
      .Check();
  return error;
}

// The error of `status`, with the reason of the caller and the window the
// call was about where it names one.
inline v8::Local<v8::Value> StatusError(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        web0_pl_status_t status,
                                        std::string_view detail = {},
                                        int64_t window_id = 0) {
  std::string text = StatusMessage(status, detail);
  if (window_id != 0) {
    text.append(" (window ");
    text.append(std::to_string(window_id));
    text.append(")");
  }
  return NamedError(isolate, context, StatusName(status), text);
}

// A plain `Error` of `text`.
inline v8::Local<v8::Value> ErrorOf(v8::Isolate* isolate,
                                    std::string_view text) {
  return v8::Exception::Error(StatusStringOf(isolate, text));
}

inline v8::Local<v8::Value> ErrorOf(v8::Local<v8::String> text) {
  return v8::Exception::Error(text);
}

inline bool ThrowError(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(ErrorOf(isolate, text));
  return false;
}

inline bool ThrowType(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(
      v8::Exception::TypeError(StatusStringOf(isolate, text)));
  return false;
}

inline bool ThrowType(v8::Isolate* isolate, v8::Local<v8::String> text) {
  isolate->ThrowException(v8::Exception::TypeError(text));
  return false;
}

inline bool ThrowRange(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(
      v8::Exception::RangeError(StatusStringOf(isolate, text)));
  return false;
}

inline void ThrowNamed(v8::Isolate* isolate,
                       v8::Local<v8::Context> context,
                       std::string_view name,
                       std::string_view text) {
  isolate->ThrowException(NamedError(isolate, context, name, text));
}

// The exception an entry of the plugin answers with: false for OK, true where
// one went out. `closed` names what the closed value of the call is.
inline bool ThrowStatus(v8::Isolate* isolate,
                        web0_pl_status_t status,
                        std::string_view closed) {
  switch (status) {
    case WEB0_PL_OK:
      return false;
    case WEB0_PL_THROW:
      return ThrowError(isolate, StatusText(WEB0_PL_THROW));
    case WEB0_PL_ERR_CLOSED:
      return ThrowType(isolate,
                       closed.empty() ? StatusText(WEB0_PL_ERR_CLOSED)
                                      : closed);
    case WEB0_PL_ERR_BORROW:
      return ThrowType(isolate, StatusText(WEB0_PL_ERR_BORROW));
    case WEB0_PL_ERR_ABI:
      return ThrowError(isolate, StatusText(WEB0_PL_ERR_ABI));
    case WEB0_PL_ERR_ARG:
      return ThrowType(isolate, StatusText(WEB0_PL_ERR_ARG));
    default:
      return ThrowError(isolate,
                        "the plugin failed: " + std::to_string(status));
  }
}

// A refused argument: a TypeError, unless a getter of the argument already
// threw, which stays the exception the page sees.
inline void RefuseIfNoPending(v8::Isolate* isolate, std::string_view text) {
  if (!isolate->HasPendingException()) {
    ThrowType(isolate, text);
  }
}

}  // namespace web0

#endif  // WEB0_PLUGIN_STATUS_H_
