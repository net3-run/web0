#ifndef WEB0_CLIENT_CAP_H_
#define WEB0_CLIENT_CAP_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "web0/include/web0_cap.h"

namespace web0 {

// A set of capabilities, as the engine in Rust keeps it: the bits of
// `web0_cap.h`. The vocabulary is closed, so a set has no bits the header
// does not name.
using CapSet = uint32_t;

// No capability at all. A window opened with this can be neither read nor
// written.
inline constexpr CapSet kNoCap = 0;

// Every capability the vocabulary has: what the startup script holds.
CapSet AllCap();

// What an application page gets without a grant: `win:read` and
// `win:write`.
CapSet AppPageCap();

// The capability of `name`, or nothing where the vocabulary has no such
// name. The names are the ones the JavaScript side writes, `win:read` among
// them.
std::optional<CapSet> CapOfName(std::string_view name);

// The capabilities the code of the client names, looked up once for the
// process. The vocabulary is closed, so a name it dropped answers nothing,
// and every caller of the table treats that as a refusal.
struct CapTable {
  std::optional<CapSet> read;
  std::optional<CapSet> write;
  std::optional<CapSet> shape;
  std::optional<CapSet> create;
  std::optional<CapSet> others;
};
const CapTable& CapOfNames();

// Parses the names of a `cap_li`. False and `error` where a name is not in
// the vocabulary: a mistyped grant is refused, never taken for a smaller
// one. An empty list is the empty set, which is a window that may do
// nothing.
bool ParseCapLi(const std::vector<std::string>& name_li,
                CapSet* cap,
                std::string* error);

// The names of `set`, space separated, for a message about a grant.
std::string CapNameLi(CapSet set);

// Whether `set` holds every capability of `need`.
inline bool HasCap(CapSet set, CapSet need) {
  return (set & need) == need;
}

// Whether every capability of `sub` is one of `super_set`: a caller hands a
// window it creates no more than it holds.
bool IsSubsetOf(CapSet sub, CapSet super_set);

}  // namespace web0

#endif  // WEB0_CLIENT_CAP_H_
