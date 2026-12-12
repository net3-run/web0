#include "web0/plugin/host_channel.h"

#include <optional>

#include "base/base64.h"
#include "base/json/json_writer.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/values.h"

namespace web0 {

namespace {

// The pieces of the call `__web0Msg` receives.
constexpr std::string_view kCallHead = "__web0Msg(";
constexpr std::string_view kCallMid = ",\"";
constexpr std::string_view kCallTail = "\")";

std::string OverCapOf(std::string_view what) {
  return base::StrCat(
      {what, " is at most ", base::NumberToString(kHostMessageByteMax),
       " bytes"});
}

}  // namespace

bool CheckHostMessage(std::string_view channel,
                      size_t bytes,
                      std::string* error) {
  if (channel.size() > kHostMessageByteMax) {
    *error = OverCapOf("a channel");
    return false;
  }
  if (bytes > kHostMessageByteMax) {
    *error = OverCapOf("a message");
    return false;
  }
  return true;
}

std::string ScriptOfHostMessage(std::string_view channel,
                                const std::vector<uint8_t>& bytes) {
  // A string is JSON as a string, quotes and control characters included. The
  // writer never refuses one.
  const std::optional<std::string> channel_json =
      base::WriteJson(base::Value(std::string(channel)));
  const std::string base64 = base::Base64Encode(bytes);
  std::string script;
  script.reserve(kCallHead.size() + channel_json->size() + kCallMid.size() +
                 base64.size() + kCallTail.size());
  script.append(kCallHead);
  script.append(*channel_json);
  script.append(kCallMid);
  script.append(base64);
  script.append(kCallTail);
  return script;
}

bool DecodeHostMessage(std::string_view channel,
                       std::string_view body,
                       std::string* out_channel,
                       std::vector<uint8_t>* out_bytes) {
  out_channel->assign(channel);
  out_bytes->clear();
  // A call that named no value carries no body, which the page reads as
  // undefined.
  if (body.empty()) {
    return true;
  }
  std::string decoded;
  if (!base::Base64Decode(body, &decoded)) {
    return false;
  }
  out_bytes->assign(decoded.begin(), decoded.end());
  return true;
}

}  // namespace web0
