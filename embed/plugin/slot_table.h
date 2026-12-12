#ifndef WEB0_PLUGIN_SLOT_TABLE_H_
#define WEB0_PLUGIN_SLOT_TABLE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/rand_util.h"

// The slots of a resource of a context (1707): one table for the values of the
// handles and one for the bytes of the buffers. A slot is addressed by a word
//
//   | generation:64-SlotBits | slot + 1:SlotBits |
//
// and 0 names no slot. A slot that comes back gets the next generation, so the
// word of the value before it names nothing, and an address of an entry never
// moves: a wrapper of V8 and a token of the plugin both keep it.
namespace web0 {

// The layout the tokens of the handles and of the buffers share.
inline constexpr uint32_t kTokenSlotBits = 20;

template <typename T, uint32_t SlotBits>
class SlotTable {
  static_assert(SlotBits > 0 && SlotBits < 64);

 public:
  static constexpr uint64_t kSlotMask = (uint64_t{1} << SlotBits) - 1;
  static constexpr uint64_t kGenerationMask =
      (uint64_t{1} << (64 - SlotBits)) - 1;
  // The greatest slot of a table: the word holds the slot and the generation.
  static constexpr size_t kMaxSlot = static_cast<size_t>(kSlotMask - 1);
  static constexpr size_t kNoSlot = static_cast<size_t>(-1);

  struct Entry {
    uint64_t generation = 0;
    T value{};
    bool live = false;
  };

  SlotTable() : SlotTable(base::RandUint64()) {}
  // A table seeded by a test that names the sequence of its generations.
  explicit SlotTable(uint64_t seed) : rng_state_(seed) {}
  SlotTable(const SlotTable&) = delete;
  SlotTable& operator=(const SlotTable&) = delete;

  static constexpr uint64_t Pack(size_t at, uint64_t generation) {
    return ((generation & kGenerationMask) << SlotBits) |
           (static_cast<uint64_t>(at) + 1);
  }

  static constexpr size_t SlotOf(uint64_t token) {
    const uint64_t low = token & kSlotMask;
    return low == 0 ? kNoSlot : static_cast<size_t>(low - 1);
  }

  static constexpr uint64_t GenerationOf(uint64_t token) {
    return token >> SlotBits;
  }

  // The generation of a slot after the one before it: never the same.
  static constexpr uint64_t NextGeneration(uint64_t generation) {
    return (generation + 1) & kGenerationMask;
  }

  // Whether `token` names the slot `at` with that generation.
  static constexpr bool Is(uint64_t token,
                           size_t slots,
                           size_t at,
                           uint64_t generation) {
    return at < slots && at <= kMaxSlot && SlotOf(token) == at &&
           GenerationOf(token) == generation;
  }

  // The entry of `token`, where it is live and of that generation; null for
  // any other word.
  Entry* Get(uint64_t token) {
    const size_t at = SlotOf(token);
    if (at >= entry_li_.size()) {
      return nullptr;
    }
    Entry* entry = entry_li_[at].get();
    if (!entry || !entry->live || entry->generation != GenerationOf(token)) {
      return nullptr;
    }
    return entry;
  }

  const Entry* Get(uint64_t token) const {
    const size_t at = SlotOf(token);
    if (at >= entry_li_.size()) {
      return nullptr;
    }
    const Entry* entry = entry_li_[at].get();
    if (!entry || !entry->live || entry->generation != GenerationOf(token)) {
      return nullptr;
    }
    return entry;
  }

  // The slots, in the order they came, with the free ones among them.
  std::vector<std::unique_ptr<Entry>>& entry_li() { return entry_li_; }
  const std::vector<std::unique_ptr<Entry>>& entry_li() const {
    return entry_li_;
  }

  // The slots the table made so far, live or free.
  size_t size() const { return entry_li_.size(); }

  // Takes `value` into a slot, a free one first, and answers the token; 0
  // where every slot of the table is taken.
  uint64_t Add(T value) {
    size_t at;
    Entry* entry;
    if (!free_li_.empty()) {
      at = free_li_.back();
      free_li_.pop_back();
      entry = entry_li_[at].get();
      entry->generation = NextGeneration(entry->generation);
    } else {
      if (entry_li_.size() > kMaxSlot) {
        return 0;
      }
      auto fresh = std::make_unique<Entry>();
      // A generation starts in the sequence of the table, whose seed is a
      // random value of the process: a word of another table, or of an entry
      // that was reused, names no value here.
      fresh->generation = FreshGeneration();
      entry = fresh.get();
      at = entry_li_.size();
      entry_li_.push_back(std::move(fresh));
    }
    entry->value = std::move(value);
    entry->live = true;
    return Pack(at, entry->generation);
  }

  // The value of `token`, which leaves the table with the slot: false where
  // the token names no live entry.
  bool Take(uint64_t token, T* out) {
    const size_t at = SlotOf(token);
    Entry* entry = Get(token);
    if (!entry) {
      return false;
    }
    *out = std::move(entry->value);
    ReleaseAt(at);
    return true;
  }

  // Lets the value of `token` go with the slot. False where the token names no
  // live entry.
  bool Release(uint64_t token) {
    const size_t at = SlotOf(token);
    if (!Get(token)) {
      return false;
    }
    ReleaseAt(at);
    return true;
  }

  // Lets the slot `at` go: its value with it, and the slot waits for the next
  // add, which gives it a generation of its own.
  void ReleaseAt(size_t at) {
    if (at >= entry_li_.size()) {
      return;
    }
    Entry* entry = entry_li_[at].get();
    if (!entry || !entry->live) {
      return;
    }
    entry->live = false;
    entry->value = T();
    free_li_.push_back(at);
  }

  // Runs `drop` on every live value, then lets the table go. The entry of a
  // value that outlives the table is not here to free.
  template <typename Drop>
  void Clear(Drop drop) {
    for (std::unique_ptr<Entry>& entry : entry_li_) {
      if (entry && entry->live) {
        entry->live = false;
        drop(entry->value);
      }
      entry.reset();
    }
    entry_li_.clear();
    free_li_.clear();
  }

  void Clear() {
    Clear([](T&) {});
  }

 private:
  // The next value of the sequence of the table: SplitMix64 over the seed, so
  // a new slot costs an add and three multiplies, not a system call.
  uint64_t FreshGeneration() {
    uint64_t z = (rng_state_ += 0x9E37'7997'F4A7'C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58'476D'1CE4'E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D0'49BB'1331'11EBULL;
    return (z ^ (z >> 31)) & kGenerationMask;
  }

  std::vector<std::unique_ptr<Entry>> entry_li_;
  std::vector<size_t> free_li_;
  // The seed comes from the entropy of the process once, and every new slot
  // takes the generation after the one before it in its own sequence.
  uint64_t rng_state_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_SLOT_TABLE_H_
