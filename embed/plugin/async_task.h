#ifndef WEB0_PLUGIN_ASYNC_TASK_H_
#define WEB0_PLUGIN_ASYNC_TASK_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <set>

#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

// Work of the plugin on a thread of the pool (0306): the block of the plugin,
// and the run and the drop of its descriptor. `drop` runs exactly once: after
// the work, in place of it where the pool never ran it, or by `DropNow` where
// the pool refused the task. The descriptor is cleared with the drop, so a task
// that outlives the block drops nothing.
class BlockingTask : public base::RefCountedThreadSafe<BlockingTask> {
 public:
  explicit BlockingTask(const web0_pl_blocking_desc_t& desc);
  BlockingTask(const BlockingTask&) = delete;
  BlockingTask& operator=(const BlockingTask&) = delete;

  // Runs the work, then drops the block.
  void Run();
  // Drops the block without running the work: the pool refused the task.
  void DropNow();

 private:
  friend class base::RefCountedThreadSafe<BlockingTask>;
  ~BlockingTask();

  // The drop of the descriptor, once, whichever path came first.
  void Drop();

  web0_pl_blocking_desc_t desc_;
  std::atomic<bool> dropped_{false};
};

// One pending future of a plugin (0306): the allocation of the plugin, the id
// its waker names, and the flag that coalesces the polls of a context.
//
// A waker may fire on any thread, while the poll and the settle of the future
// run on the sequence of the context. The entry holds a reference, so a wake
// that raced a settle or a close only posts a task that finds `closed` and
// touches nothing.
class FutureEntry : public base::RefCountedThreadSafe<FutureEntry> {
 public:
  FutureEntry();

  // The id of the waker of this future, never 0.
  uint64_t id = 0;
  // The head the plugin handed over: `poll` and `drop` with the allocation.
  web0_pl_future_t future = {};
  // The settle of one poll, on `runner`: the owner of the entry settles the
  // promise and then lets the entry go.
  base::RepeatingCallback<void(FutureEntry&)> poll;
  // The sequence the polls run on, null where the context has none.
  scoped_refptr<base::SequencedTaskRunner> runner;
  // One poll task of this entry is posted and not run yet.
  std::atomic<bool> posted{false};
  // The future settled or its context closed: a queued poll task sees it and
  // touches nothing of the context.
  std::atomic<bool> closed{false};

 private:
  friend class base::RefCountedThreadSafe<FutureEntry>;
  ~FutureEntry();
};

using FutureEntryRef = scoped_refptr<FutureEntry>;

// The pending futures of one context, and the process-wide wake table that
// names them (0306). The table lives on the sequence of the context, from the
// first future to the close; `Wake` is the one call another thread makes, and
// it only reads an atomic flag and posts a task.
class AsyncTable {
 public:
  // `poll` settles one future on `runner`; a null runner is a context that
  // cannot wait, and its pending futures are settled at once.
  AsyncTable(scoped_refptr<base::SequencedTaskRunner> runner,
             base::RepeatingCallback<void(FutureEntry&)> poll);
  AsyncTable(const AsyncTable&) = delete;
  AsyncTable& operator=(const AsyncTable&) = delete;
  ~AsyncTable();

  // Takes `future` while it is pending and answers the id its waker names, 0
  // where the table is closed. The table owns the allocation of the plugin
  // until Settle or Close.
  uint64_t Add(const web0_pl_future_t& future);

  // Whether a pending future of this table can be polled again.
  bool has_runner() const { return runner_ != nullptr; }
  // The number of futures that are pending.
  size_t size() const { return id_li_.size(); }
  bool is_closed() const { return closed_; }

  // Lets the future `id` go: it leaves the wake table and `drop(data)` runs
  // once. Called on the runner, after the promise settled.
  void Settle(uint64_t id);

  // Lets every future left go, each with one drop, and refuses new ones. Called
  // on the runner, before the state of the context goes.
  void Close();

  // The wake of the waker `id`, from any thread: posts one poll of the entry,
  // or does nothing where it settled or its context closed.
  static void Wake(uint64_t id);

 private:
  // The poll task of an entry: clears `posted`, then settles the future.
  static void PollPosted(FutureEntryRef entry);

  scoped_refptr<base::SequencedTaskRunner> runner_;
  base::RepeatingCallback<void(FutureEntry&)> poll_;
  // The ids this context still polls: a set, so a settle is a lookup and not a
  // scan of every future of the context.
  std::set<uint64_t> id_li_;
  bool closed_ = false;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_ASYNC_TASK_H_
