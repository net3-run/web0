#ifndef WEB0_PLUGIN_ID_H_
#define WEB0_PLUGIN_ID_H_

#include <atomic>
#include <cstdint>

// The ids of the process (0311, 1707): one counter, and the kind of the entry
// in the high byte.
//
//   | kind:8 | counter:56 |
//
// One word names one entry of one table for as long as the process lives, so a
// late wake or a late call names that entry or nothing. The kind lets a table
// refuse an id of another table before it looks, and `off` of the script picks
// the table of a subscription by it. The kind stays inside the host: a script
// sees the counter alone, which a number of JavaScript holds exactly.
namespace web0 {

enum class IdKind : uint8_t {
  // A slot of a window operation, and the context of a caller, which the call
  // of a waker names.
  kCall,
  // A subscription to the events of a window.
  kSubscription,
  // A message of the host channel, from a page or to one.
  kMessage,
  // A pending future of a plugin.
  kWaker,
  // A channel of the callbacks of a page.
  kChannel,
  // A subscription of the startup script to an app event.
  kAppEvent,
  // An ask a script or a subscriber answers.
  kAsk,
};

inline constexpr uint32_t kIdKindBits = 8;
inline constexpr uint32_t kIdKindShift = 64 - kIdKindBits;
inline constexpr uint64_t kIdCountMask = (uint64_t{1} << kIdKindShift) - 1;
// The counter a script sees: the safe range of the integers of JavaScript.
inline constexpr uint64_t kIdNumberMask = (uint64_t{1} << 53) - 1;

// The id of the next entry of `kind`, never 0 and never given twice. The
// counter turns over past 2^56 ids, which no process reaches.
inline uint64_t AllocId(IdKind kind) {
  static std::atomic<uint64_t> next{0};
  const uint64_t count = next.fetch_add(1, std::memory_order_relaxed) + 1;
  return (static_cast<uint64_t>(kind) << kIdKindShift) | (count & kIdCountMask);
}

constexpr IdKind IdKindOf(uint64_t id) {
  return static_cast<IdKind>(id >> kIdKindShift);
}

// The word of `id` a script holds: the kind is no part of it.
constexpr uint64_t IdNumber(uint64_t id) {
  return id & kIdNumberMask;
}

// The id of `kind` a script named by the word it held.
constexpr uint64_t IdOf(IdKind kind, uint64_t number) {
  return (static_cast<uint64_t>(kind) << kIdKindShift) |
         (number & kIdNumberMask);
}

}  // namespace web0

#endif  // WEB0_PLUGIN_ID_H_
