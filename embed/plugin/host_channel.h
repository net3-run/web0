// The host channel of the messages between a page and the startup script
// (1303): the one place that knows their caps.

#ifndef WEB0_PLUGIN_HOST_CHANNEL_H_
#define WEB0_PLUGIN_HOST_CHANNEL_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace web0 {

// The most bytes one message of the host channel carries: the page refuses a
// larger ask before it leaves the renderer, and the service refuses one the
// startup script made. The bytes of the wire and the ones of the stores the
// message moves count together (2002).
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

}  // namespace web0

#endif  // WEB0_PLUGIN_HOST_CHANNEL_H_
