#ifndef WEB0_PLUGIN_WAKE_TABLE_H_
#define WEB0_PLUGIN_WAKE_TABLE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "absl/container/flat_hash_map.h"
#include "absl/synchronization/mutex.h"
#include "base/no_destructor.h"

// The entries one wake names, by the id of the process (0311, 1707). A future
// of a plugin, a channel of a page and the drain of the builtin calls of a
// context all wake by an id from another thread; the table of each of them is
// the same type, and the low bits of the id pick one of its shards, so the
// wakes of different contexts do not meet on one lock. The id carries its
// kind, so a table of one kind never meets the entry of another.
namespace web0 {

template <typename T>
class WakeTable {
 public:
  // The one table of the process for the entries of this type.
  static WakeTable& Get() {
    static base::NoDestructor<WakeTable> table;
    return *table;
  }

  WakeTable() = default;
  WakeTable(const WakeTable&) = delete;
  WakeTable& operator=(const WakeTable&) = delete;

  // Keeps `entry` under `id`, where it is there already.
  void Register(uint64_t id, T entry) {
    Shard& shard = ShardOf(id);
    absl::MutexLock lock(&shard.lock);
    shard.entry_li.insert_or_assign(id, std::move(entry));
  }

  // The entry of `id`, where it is still there.
  bool Find(uint64_t id, T* out) const {
    const Shard& shard = ShardOf(id);
    absl::MutexLock lock(&shard.lock);
    const auto at = shard.entry_li.find(id);
    if (at == shard.entry_li.end()) {
      return false;
    }
    *out = at->second;
    return true;
  }

  // Takes the entry of `id` out of the table; false where it is gone.
  bool Take(uint64_t id, T* out) {
    Shard& shard = ShardOf(id);
    absl::MutexLock lock(&shard.lock);
    const auto at = shard.entry_li.find(id);
    if (at == shard.entry_li.end()) {
      return false;
    }
    *out = std::move(at->second);
    shard.entry_li.erase(at);
    return true;
  }

  // Runs `fn` on a copy of the entry of `id`, outside the lock: the copy keeps
  // the entry alive through the wake, and a take that lands under it only means
  // the wake finds what it left.
  template <typename Fn>
  void Wake(uint64_t id, Fn fn) {
    T entry;
    {
      const Shard& shard = ShardOf(id);
      absl::MutexLock lock(&shard.lock);
      const auto at = shard.entry_li.find(id);
      if (at == shard.entry_li.end()) {
        return;
      }
      entry = at->second;
    }
    fn(entry);
  }

 private:
  // The number of shards, a power of two the mask of the id takes.
  static constexpr size_t kShardCount = 16;

  struct Shard {
    mutable absl::Mutex lock;
    absl::flat_hash_map<uint64_t, T> entry_li;
  };

  Shard& ShardOf(uint64_t id) { return shard_li_[id & (kShardCount - 1)]; }
  const Shard& ShardOf(uint64_t id) const {
    return shard_li_[id & (kShardCount - 1)];
  }

  std::array<Shard, kShardCount> shard_li_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_WAKE_TABLE_H_
