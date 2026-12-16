#ifndef WEB0_PLUGIN_GRANT_TABLE_H_
#define WEB0_PLUGIN_GRANT_TABLE_H_

#include <cstdint>
#include <optional>
#include <string_view>

namespace web0 {

// The grants of the windows of the process (1603).
//
// The UI thread publishes the capability set of a window under the token of
// its main frame when the frame commits, and clears it when the frame moves or
// the window goes. The renderer reads the table at the install and at every
// bind: it never trusts a value of JS, and a missing entry is no capability.
// The table is one of the process, in the single process layout of the client,
// and every thread may read it.
void GrantPublish(uint64_t token_hi,
                  uint64_t token_lo,
                  int64_t window_id,
                  uint32_t grant,
                  std::string_view origin);
void GrantClear(uint64_t token_hi, uint64_t token_lo);
void GrantClearWindow(int64_t window_id);
// Forgets every grant, at the end of the client and in a test.
void GrantReset();

// The grant of the window whose main frame is the token, where it is there.
std::optional<uint32_t> GrantOfToken(uint64_t token_hi, uint64_t token_lo);
// The window whose main frame is the token, where the UI thread published it.
// The synchronous `self()` of a page reads it (1303).
std::optional<int64_t> GrantWindowOfToken(uint64_t token_hi, uint64_t token_lo);
// The grant of the one window whose main frame committed `origin`; no value
// where no window or more than one could be it. A worker has no token, and
// this is how it resolves the window it speaks for.
std::optional<uint32_t> GrantOfOrigin(std::string_view origin);

}  // namespace web0

#endif  // WEB0_PLUGIN_GRANT_TABLE_H_
