#ifndef WEB0_PLUGIN_EVENT_KIND_H_
#define WEB0_PLUGIN_EVENT_KIND_H_

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "web0/include/web0_plugin.h"

// The one table of the events of a window, and the one of the events of the
// application (1302, 1303, 1604). The JavaScript names, the bits of the ABI
// and the merge channels of the host service all come from here.
namespace web0 {

// What happened to a window, as the listeners of the manager get it. The
// kinds the native window and the page make alike; the manager turns them
// into the events of the plugins (1302, 1303). The close of the window is no
// kind of this list: `WindowClosed` says it, once the window is gone.
enum class WindowEventKind {
  kMoved,
  kResized,
  kFocused,
  kBlurred,
  // The window came back, or went off the screen.
  kShown,
  kHidden,
  // The first document of the window finished loading (1303).
  kReady,
  // The text of the title bar changed (1303).
  kTitle,
  // The page of the window stopped answering (1303).
  kUnresponsive,
};

struct EventKind {
  // The name the JavaScript side writes.
  const char* name;
  // The kind of WEB0_PL_EVENT_*.
  int32_t kind;
  // The channel of the mergeable events: the events of one channel replace
  // each other while one task is in flight (1605). -1 for a sequential kind.
  int channel;
  // Whether the kind merges: `channel` is one where it does.
  bool merge;
  // The kind of the client, or -1 for one the client never makes (closed,
  // close).
  int32_t window_kind;
};

// The kinds of the ABI, in the order of their bits (WEB0_PL_EVENT_*).
inline constexpr EventKind kEventKindLi[] = {
    {"moved", WEB0_PL_EVENT_MOVED, 0, true,
     static_cast<int32_t>(WindowEventKind::kMoved)},
    {"resized", WEB0_PL_EVENT_RESIZED, 1, true,
     static_cast<int32_t>(WindowEventKind::kResized)},
    {"focused", WEB0_PL_EVENT_FOCUSED, 2, true,
     static_cast<int32_t>(WindowEventKind::kFocused)},
    {"blurred", WEB0_PL_EVENT_BLURRED, 2, true,
     static_cast<int32_t>(WindowEventKind::kBlurred)},
    {"closed", WEB0_PL_EVENT_CLOSED, -1, false, -1},
    {"shown", WEB0_PL_EVENT_SHOWN, 3, true,
     static_cast<int32_t>(WindowEventKind::kShown)},
    {"hidden", WEB0_PL_EVENT_HIDDEN, 3, true,
     static_cast<int32_t>(WindowEventKind::kHidden)},
    {"ready", WEB0_PL_EVENT_READY, -1, false,
     static_cast<int32_t>(WindowEventKind::kReady)},
    {"close", WEB0_PL_EVENT_CLOSE, -1, false, -1},
    {"title", WEB0_PL_EVENT_TITLE, 4, true,
     static_cast<int32_t>(WindowEventKind::kTitle)},
    {"unresponsive", WEB0_PL_EVENT_UNRESPONSIVE, -1, false,
     static_cast<int32_t>(WindowEventKind::kUnresponsive)},
};

inline base::span<const EventKind> EventKindLi() {
  return kEventKindLi;
}

// The count follows the bits of the ABI, never a number of its own.
inline constexpr int kEventKindCount =
    std::bit_width(static_cast<uint32_t>(WEB0_PL_EVENT_ALL));

static_assert(std::size(kEventKindLi) == kEventKindCount,
              "the event table and the bits of the ABI disagree");
static_assert([] {
  int32_t kind = 0;
  for (const EventKind& event : kEventKindLi) {
    if (event.kind != kind++ || event.merge != (event.channel >= 0)) {
      return false;
    }
  }
  return true;
}(), "the event table is not in the order of the bits");

// The mergeable channels of the host service, and the one of a kind: -1 for a
// sequential kind, whose events never merge and never drop.
inline constexpr int kEventChannelSequential = -1;
inline constexpr int EventChannelCount() {
  int count = 0;
  for (const EventKind& event : kEventKindLi) {
    if (event.merge && event.channel >= count) {
      count = event.channel + 1;
    }
  }
  return count;
}
inline constexpr std::array<int8_t, kEventKindCount> EventChannelLi() {
  std::array<int8_t, kEventKindCount> channel_li{};
  for (const EventKind& event : kEventKindLi) {
    UNSAFE_BUFFERS(channel_li[event.kind] =
                       event.merge ? static_cast<int8_t>(event.channel) : -1);
  }
  return channel_li;
}
inline constexpr std::array<int8_t, kEventKindCount> kEventChannelLi =
    EventChannelLi();

inline constexpr int ChannelOfKind(int32_t kind) {
  if (kind < 0 || kind >= kEventKindCount) {
    return kEventChannelSequential;
  }
  return UNSAFE_BUFFERS(kEventChannelLi[kind]);
}

// The event of a window for a kind of the ABI, 0 where the kind is unknown.
inline constexpr uint32_t KindBit(int32_t kind) {
  return kind >= 0 && kind < kEventKindCount
             ? (1u << kind) & WEB0_PL_EVENT_ALL
             : 0;
}

inline const EventKind* EventKindOf(int32_t kind) {
  if (kind < 0 || kind >= kEventKindCount) {
    return nullptr;
  }
  return UNSAFE_BUFFERS(&kEventKindLi[kind]);
}

inline std::optional<int32_t> EventKindOfName(std::string_view name) {
  for (const EventKind& event : kEventKindLi) {
    if (name == event.name) {
      return event.kind;
    }
  }
  return std::nullopt;
}

// The mask of the ABI an `on` names, 0 for a name the table does not have.
inline uint32_t EventMaskOfName(std::string_view name) {
  const std::optional<int32_t> kind = EventKindOfName(name);
  return kind ? 1u << *kind : 0;
}

inline std::string_view EventNameOfKind(int32_t kind) {
  const EventKind* event = EventKindOf(kind);
  return event ? std::string_view(event->name) : std::string_view();
}

// The kind of the ABI a kind of the client is (1302, 1303).
inline constexpr int32_t AbiEventOf(WindowEventKind kind) {
  for (const EventKind& event : kEventKindLi) {
    if (event.window_kind == static_cast<int32_t>(kind)) {
      return event.kind;
    }
  }
  return -1;
}

// The kind of the client of a kind of the ABI, where the client makes one.
inline std::optional<WindowEventKind> WindowEventKindOf(int32_t kind) {
  const EventKind* event = EventKindOf(kind);
  if (!event || event->window_kind < 0) {
    return std::nullopt;
  }
  return static_cast<WindowEventKind>(event->window_kind);
}

// The kinds the events of the application name (1604). The vocabulary is
// closed: an `on` with a name outside it throws.
enum class AppEventKind : uint32_t {
  kBeforeQuit = 0,       // an exit began; the script may block it a while
  kWindowAllClosed = 1,  // the last window is gone
  kNewWindow = 2,        // a page asked for a window; the script may open one
  kUnresponsive = 3,     // the page of a window stopped answering
  kError = 4,            // an uncaught error of the startup script itself
  kOpenUrl = 5,          // the system handed the application a URL (2006)
};

struct AppEventEntry {
  const char* name;
  AppEventKind kind;
};

inline constexpr AppEventEntry kAppEventNameLi[] = {
    {"before_quit", AppEventKind::kBeforeQuit},
    {"window_all_closed", AppEventKind::kWindowAllClosed},
    {"new_window", AppEventKind::kNewWindow},
    {"unresponsive", AppEventKind::kUnresponsive},
    {"error", AppEventKind::kError},
    {"open_url", AppEventKind::kOpenUrl},
};

inline base::span<const AppEventEntry> AppEventNameLi() {
  return kAppEventNameLi;
}

inline constexpr uint32_t kAppEventCount = std::size(kAppEventNameLi);
inline constexpr uint32_t kAppEventAll = (1u << kAppEventCount) - 1;

static_assert([] {
  uint32_t kind = 0;
  for (const AppEventEntry& event : kAppEventNameLi) {
    if (static_cast<uint32_t>(event.kind) != kind++) {
      return false;
    }
  }
  return true;
}(), "the app event table is not in the order of the bits");

inline constexpr uint32_t AppEventBit(AppEventKind kind) {
  return 1u << static_cast<uint32_t>(kind);
}

// The kind `name` names, where the vocabulary of `on` has it.
inline std::optional<AppEventKind> AppEventOfName(std::string_view name) {
  for (const AppEventEntry& entry : kAppEventNameLi) {
    if (name == entry.name) {
      return entry.kind;
    }
  }
  return std::nullopt;
}

// The name of `kind`, for a message about it.
inline std::string_view AppEventName(AppEventKind kind) {
  for (const AppEventEntry& entry : kAppEventNameLi) {
    if (entry.kind == kind) {
      return entry.name;
    }
  }
  return std::string_view();
}

}  // namespace web0

#endif  // WEB0_PLUGIN_EVENT_KIND_H_
