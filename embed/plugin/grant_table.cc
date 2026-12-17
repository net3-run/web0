#include "web0/plugin/grant_table.h"

#include <string>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

namespace web0 {

namespace {

// One grant, as the UI thread published it.
struct Grant {
  int64_t window_id = 0;
  uint32_t cap = 0;
  std::string origin;
};

base::Lock& GrantLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

// The token pair is the key, under `absl::Hash` of the flat table: the grants
// of a frame are found once per bind, and the table is read on every thread
// (2505).
absl::flat_hash_map<std::pair<uint64_t, uint64_t>, Grant>& GrantLi() {
  static base::NoDestructor<
      absl::flat_hash_map<std::pair<uint64_t, uint64_t>, Grant>>
      grant_li;
  return *grant_li;
}

}  // namespace

void GrantPublish(uint64_t token_hi,
                  uint64_t token_lo,
                  int64_t window_id,
                  uint32_t grant,
                  std::string_view origin) {
  Grant entry;
  entry.window_id = window_id;
  entry.cap = grant;
  entry.origin.assign(origin.data(), origin.size());
  base::AutoLock lock(GrantLock());
  GrantLi().insert_or_assign({token_hi, token_lo}, std::move(entry));
}

void GrantClear(uint64_t token_hi, uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  GrantLi().erase({token_hi, token_lo});
}

void GrantClearWindow(int64_t window_id) {
  base::AutoLock lock(GrantLock());
  absl::erase_if(GrantLi(), [window_id](const auto& item) {
    return item.second.window_id == window_id;
  });
}

void GrantReset() {
  base::AutoLock lock(GrantLock());
  GrantLi().clear();
}

std::optional<uint32_t> GrantOfToken(uint64_t token_hi, uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  const auto at = GrantLi().find({token_hi, token_lo});
  if (at == GrantLi().end()) {
    return std::nullopt;
  }
  return at->second.cap;
}

std::optional<int64_t> GrantWindowOfToken(uint64_t token_hi,
                                          uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  const auto at = GrantLi().find({token_hi, token_lo});
  if (at == GrantLi().end()) {
    return std::nullopt;
  }
  return at->second.window_id;
}

std::optional<uint32_t> GrantOfOrigin(std::string_view origin) {
  if (origin.empty()) {
    // An opaque document (a web window, a data: page) has no origin a worker
    // could speak for.
    return std::nullopt;
  }
  base::AutoLock lock(GrantLock());
  // One window of the origin, with one grant: a second window, or another
  // grant of the same window (a stale token), is no answer, and the caller
  // gets no capability at all.
  const Grant* found = nullptr;
  for (const auto& [token, entry] : GrantLi()) {
    if (entry.origin != origin) {
      continue;
    }
    if (found &&
        (found->window_id != entry.window_id || found->cap != entry.cap)) {
      return std::nullopt;
    }
    if (!found) {
      found = &entry;
    }
  }
  if (!found) {
    return std::nullopt;
  }
  return found->cap;
}

}  // namespace web0
