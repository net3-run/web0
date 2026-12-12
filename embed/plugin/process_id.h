#ifndef WEB0_PLUGIN_PROCESS_ID_H_
#define WEB0_PLUGIN_PROCESS_ID_H_

#include <atomic>
#include <cstdint>

// The ids of the process (0311): one counter for the wakers and the channels,
// which the host service of 1307 joins. An id is never 0 and never given twice,
// so a late wake or a late call names one entry for its whole life. The counter
// only turns over past 2^64 ids, which no process reaches.
namespace web0 {

inline uint64_t NextProcessId() {
  static std::atomic<uint64_t> next{1};
  uint64_t id = next.fetch_add(1, std::memory_order_relaxed);
  if (id == 0) {
    id = next.fetch_add(1, std::memory_order_relaxed);
  }
  return id;
}

}  // namespace web0

#endif  // WEB0_PLUGIN_PROCESS_ID_H_
