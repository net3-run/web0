// The host channel of the messages between a page and the startup script
// (1303): the one place that knows their caps, the script that carries one
// into a page, and the bytes that come back out of it.

#ifndef WEB0_PLUGIN_HOST_CHANNEL_H_
#define WEB0_PLUGIN_HOST_CHANNEL_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace web0 {

// The most bytes one message of the host channel carries: the page refuses a
// larger ask before it leaves the renderer, and the service refuses one the
// startup script made.
inline constexpr size_t kHostMessageByteMax = 1024 * 1024;
// The most messages of the host channel that wait at once: a channel that is
// full drops the newest ask, never an older one.
inline constexpr size_t kHostMessageInFlightMax = 1024;

// Checks one message of the host channel: the body of `bytes` and the length
// of `channel` are each at most `kHostMessageByteMax`. False and `error` where
// one is over: the text of the RangeError the caller throws.
bool CheckHostMessage(std::string_view channel,
                      size_t bytes,
                      std::string* error);

// The script the client runs in a page for one message of the startup
// script: `__web0Msg("<channel>","<base64>")`. The channel goes as a string of
// JSON, since a script is the only way into a page from the UI thread.
std::string ScriptOfHostMessage(std::string_view channel,
                                const std::vector<uint8_t>& bytes);

// Decodes the arguments `__web0Msg` received: the channel, and the bytes as a
// text of base64, empty where the message carried no value. False where the
// body is not base64.
bool DecodeHostMessage(std::string_view channel,
                       std::string_view body,
                       std::string* out_channel,
                       std::vector<uint8_t>* out_bytes);

}  // namespace web0

#endif  // WEB0_PLUGIN_HOST_CHANNEL_H_
