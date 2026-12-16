#include "web0/plugin/host_channel.h"

#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"

namespace web0 {

namespace {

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

}  // namespace web0
