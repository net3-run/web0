#ifndef WEB0_PLUGIN_CAP_H_
#define WEB0_PLUGIN_CAP_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/no_destructor.h"
#include "web0/include/web0_cap.h"

// The capability vocabulary of web0 (1602): one table of the names the
// JavaScript side writes and the bits of `web0_cap.h`, the actions of the
// window calls and the capability each one asks for. The Rust crate is the
// authority of the names and the bits; the table is parsed from it once and
// kept for the process.
namespace web0 {

// A set of capabilities, as the engine in Rust keeps it: the bits of
// `web0_cap.h`. The vocabulary is closed, so a set has no bits the header
// does not name.
using CapSet = uint32_t;

// No capability at all. A window opened with this can be neither read nor
// written.
inline constexpr CapSet kNoCap = 0;

struct CapEntry {
  std::string_view name;
  CapSet bit;
};

// The vocabulary, in the order of the bits. The names come from the Rust
// crate on the first call, and never change after it.
inline base::span<const CapEntry> CapNameLi() {
  static const base::NoDestructor<std::vector<CapEntry>> name_li([] {
    std::vector<CapEntry> out;
    for (uint32_t bits = web0_cap_all(); bits != 0; bits &= bits - 1) {
      const uint32_t bit = bits & (0u - bits);
      const web0_cap_text_t name = web0_cap_name(bit);
      if (name.at && name.len != 0) {
        out.push_back({std::string_view(name.at, name.len), bit});
      }
    }
    return out;
  }());
  return *name_li;
}

// Every capability the vocabulary has: what the startup script holds.
inline CapSet AllCap() {
  return web0_cap_all();
}

// What an application page gets without a grant: `win:read` and
// `win:write`.
inline CapSet AppPageCap() {
  return web0_cap_app_page();
}

// The capability of `name`, or nothing where the vocabulary has no such
// name. The names are the ones the JavaScript side writes, `win:read` among
// them.
inline std::optional<CapSet> CapOfName(std::string_view name) {
  for (const CapEntry& cap : CapNameLi()) {
    if (cap.name == name) {
      return cap.bit;
    }
  }
  return std::nullopt;
}

// The name of the one capability `bit`, where `bit` names one.
inline std::string_view CapName(CapSet bit) {
  for (const CapEntry& cap : CapNameLi()) {
    if (cap.bit == bit) {
      return cap.name;
    }
  }
  return std::string_view();
}

// The names of `set`, space separated, for a message about a grant.
inline std::string CapNameLi(CapSet set) {
  std::string text;
  for (const CapEntry& cap : CapNameLi()) {
    if ((set & cap.bit) == 0) {
      continue;
    }
    if (!text.empty()) {
      text.push_back(' ');
    }
    text.append(cap.name);
  }
  return text;
}

// Parses the names of a `cap_li`. False and `error` where a name is not in
// the vocabulary: a mistyped grant is refused, never taken for a smaller
// one. An empty list is the empty set, which is a window that may do
// nothing.
inline bool ParseCapLi(const std::vector<std::string>& name_li,
                       CapSet* cap,
                       std::string* error) {
  CapSet set = kNoCap;
  for (const std::string& name : name_li) {
    const std::optional<CapSet> bit = CapOfName(name);
    if (!bit) {
      *error = "there is no capability named '" + name + "'";
      return false;
    }
    set |= *bit;
  }
  *cap = set;
  return true;
}

// Whether `set` holds every capability of `need`.
inline bool HasCap(CapSet set, CapSet need) {
  return (set & need) == need;
}

// Whether every capability of `sub` is one of `super_set`: a caller hands a
// window it creates no more than it holds.
inline bool IsSubsetOf(CapSet sub, CapSet super_set) {
  return web0_cap_subset(sub, super_set);
}

// What a source may do with a window: the capability model of 1602, as the
// operations of the plugin calls and the window manager name it.
enum class WindowAction {
  kRead,
  kWrite,
  kShape,
  kCreate,
  kOthers,
};

// The name of an action in a log or an error, and the capability it asks for.
struct WindowActionEntry {
  const char* name;
  const char* cap;
};

inline constexpr WindowActionEntry kWindowActionEntryLi[] = {
    {"read", "win:read"},
    {"write", "win:write"},
    {"shape", "win:shape"},
    {"create", "win:create"},
    {"others", "win:others"},
};

inline std::string_view ActionName(WindowAction action) {
  return UNSAFE_BUFFERS(
      kWindowActionEntryLi[static_cast<size_t>(action)].name);
}

// The capability an action asks for: no value for a name the vocabulary
// dropped, which no caller treats as a grant.
inline const std::optional<CapSet>& CapOf(WindowAction action) {
  static const std::array<std::optional<CapSet>, std::size(kWindowActionEntryLi)>
      cap_li = [] {
        std::array<std::optional<CapSet>,
                   std::size(kWindowActionEntryLi)>
            out;
        for (size_t at = 0; at < out.size(); ++at) {
          out[at] = CapOfName(
              UNSAFE_BUFFERS(kWindowActionEntryLi[at].cap));
        }
        return out;
      }();
  return UNSAFE_BUFFERS(cap_li[static_cast<size_t>(action)]);
}

// What one window operation asks the UI thread for.
enum class WindowOpKind {
  kCreate,
  kClose,
  kShow,
  kHide,
  kBoundsGet,
  kBoundsSet,
  kMove,
  kDrag,
  kIgnoreMouse,
  kShapeSet,
  // The operations of 1303.
  kTitleGet,
  kTitleSet,
  kFocus,
  kMinimize,
  kMaximize,
  kRestore,
  // One round trip that changes what it names.
  kSet,
};

// The capability an operation asks for (1602, 1303).
inline constexpr WindowAction kWindowActionOfLi[] = {
    WindowAction::kCreate,      // kCreate
    WindowAction::kWrite,       // kClose
    WindowAction::kWrite,       // kShow
    WindowAction::kWrite,       // kHide
    WindowAction::kRead,        // kBoundsGet
    WindowAction::kWrite,       // kBoundsSet
    WindowAction::kWrite,       // kMove
    WindowAction::kWrite,       // kDrag
    WindowAction::kShape,       // kIgnoreMouse
    WindowAction::kShape,       // kShapeSet
    WindowAction::kRead,        // kTitleGet
    WindowAction::kWrite,       // kTitleSet
    WindowAction::kWrite,       // kFocus
    WindowAction::kWrite,       // kMinimize
    WindowAction::kWrite,       // kMaximize
    WindowAction::kWrite,       // kRestore
    WindowAction::kWrite,       // kSet
};
static_assert(std::size(kWindowActionOfLi) ==
                  static_cast<size_t>(WindowOpKind::kSet) + 1,
              "an operation of the ABI has no action");

inline constexpr WindowAction WindowActionOf(WindowOpKind kind) {
  return UNSAFE_BUFFERS(kWindowActionOfLi[static_cast<size_t>(kind)]);
}

}  // namespace web0

#endif  // WEB0_PLUGIN_CAP_H_
