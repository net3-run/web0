#ifndef WEB0_PLUGIN_WAKE_TABLE_H_
#define WEB0_PLUGIN_WAKE_TABLE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

// The entries one wake names, by the id of the process (0311, 1707). A future
// of a plugin, a channel of a page and the drain of the builtin calls of a
// context all wake by an id from another thread; the table of each of them is
// the same type, and one lock guards it. The id carries its kind, so a table of
// one kind never meets the entry of another.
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
    base::AutoLock lock(lock_);
    entry_li_.insert_or_assign(id, std::move(entry));
  }

  // The entry of `id`, where it is still there.
  bool Find(uint64_t id, T* out) const {
    base::AutoLock lock(lock_);
    const auto at = entry_li_.find(id);
    if (at == entry_li_.end()) {
      return false;
    }
    *out = at->second;
    return true;
  }

  // Takes the entry of `id` out of the table; false where it is gone.
  bool Take(uint64_t id, T* out) {
    base::AutoLock lock(lock_);
    const auto at = entry_li_.find(id);
    if (at == entry_li_.end()) {
      return false;
    }
    *out = std::move(at->second);
    entry_li_.erase(at);
    return true;
  }

  // Runs `fn` on a copy of the entry of `id`, outside the lock: the copy keeps
  // the entry alive through the wake, and a take that lands under it only means
  // the wake finds what it left.
  template <typename Fn>
  void Wake(uint64_t id, Fn fn) {
    T entry;
    {
      base::AutoLock lock(lock_);
      const auto at = entry_li_.find(id);
      if (at == entry_li_.end()) {
        return;
      }
      entry = at->second;
    }
    fn(entry);
  }

  // Runs `fn` on every entry as the table goes.
  template <typename Fn>
  void Clear(Fn fn) {
    base::AutoLock lock(lock_);
    for (auto& [id, entry] : entry_li_) {
      fn(entry);
    }
    entry_li_.clear();
  }

  void Clear() {
    Clear([](T&) {});
  }

  size_t size() const {
    base::AutoLock lock(lock_);
    return entry_li_.size();
  }

 private:
  mutable base::Lock lock_;
  std::map<uint64_t, T> entry_li_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_WAKE_TABLE_H_
