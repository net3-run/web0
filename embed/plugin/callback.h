// The callbacks of the page (0308): the calls of a JS function of the plugin,
// and the channels that carry the work of another thread to the sequence of
// the context. The function lives in the context of its thread; the descriptors
// of the calls cross any thread, and each of them frees exactly once.

#ifndef WEB0_PLUGIN_CALLBACK_H_
#define WEB0_PLUGIN_CALLBACK_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-persistent-handle.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

// One call of a channel, with the descriptor of the plugin. The state moves
// from kQueued to kRunning and kDone on the sequence of the context, or from
// kQueued to kCancelled where the channel or the context lets it go first;
// `drop(data)` runs exactly once, after the run or in place of it.
class ChannelTask : public base::RefCountedThreadSafe<ChannelTask> {
 public:
  explicit ChannelTask(const web0_pl_channel_desc_t& desc);
  ChannelTask(const ChannelTask&) = delete;
  ChannelTask& operator=(const ChannelTask&) = delete;

  // Runs the descriptor with the function of the channel and drops it. Answers
  // the status of the run, WEB0_PL_ERR_CLOSED where the call went already.
  web0_pl_status_t Run(web0_pl_env_t env, web0_pl_value_t fn);
  // Drops the descriptor without running it; a running or done one is left.
  void Cancel();
  // Gives the descriptor back to the plugin: the call never runs nor drops it,
  // for the host that refused the post and answers a status the plugin frees
  // its allocation for.
  void Abandon();

 private:
  friend class base::RefCountedThreadSafe<ChannelTask>;
  ~ChannelTask();

  // The states of one call: queued, running, done, or cancelled before it ran.
  enum State { kQueued = 0, kRunning, kDone, kCancelled };

  // The drop of the descriptor, once, whichever path came first.
  void Drop();

  web0_pl_channel_desc_t desc_;
  std::atomic<int> state_;
};

using ChannelTaskRef = scoped_refptr<ChannelTask>;

// The run of one call on the sequence of a context, with the channel and the
// task of the call. The context of a page enters its context and calls the
// function of the entry; the host of a test installs its own.
class ChannelEntry;
using ChannelRunCallback =
    base::RepeatingCallback<void(ChannelEntry&, ChannelTask&)>;

// One channel of a context: the JS function the page handed over and the
// sequence the calls run on. The function and the run belong to the thread of
// the isolate; a call comes from any thread, so the task of the call carries
// its own descriptor and the flag of the channel is atomic.
class ChannelEntry : public base::RefCountedThreadSafe<ChannelEntry> {
 public:
  ChannelEntry();
  ChannelEntry(const ChannelEntry&) = delete;
  ChannelEntry& operator=(const ChannelEntry&) = delete;

  // The id of the process, never 0.
  uint64_t id = 0;
  // The sequence of the context the calls run on; a run touches the context on
  // that sequence alone.
  scoped_refptr<base::SequencedTaskRunner> runner;
  // The flag of the context: a call that finds it down touches nothing.
  std::shared_ptr<std::atomic<bool>> alive;
  // The function of the page, on the thread of the isolate alone.
  v8::Global<v8::Function> fn;
  // The run of one call on the sequence of the context.
  ChannelRunCallback run;
  // The channel let go by a drop or by the close of the context: a queued call
  // finds it and cancels its descriptor.
  std::atomic<bool> closed{false};

 private:
  friend class base::RefCountedThreadSafe<ChannelEntry>;
  ~ChannelEntry();
};

using ChannelEntryRef = scoped_refptr<ChannelEntry>;

// The channels of one context, on the thread of its isolate: `Add` keeps a
// function, and `Close` lets every function go. The registry of the ids is the
// process-wide one of the module; the table holds the entries until the close,
// so a channel dropped from another thread resets its function there.
class ChannelTable {
 public:
  // `alive` is the flag of the context: a call of a channel that finds it down
  // touches nothing.
  explicit ChannelTable(std::shared_ptr<std::atomic<bool>> alive);
  ~ChannelTable();
  ChannelTable(const ChannelTable&) = delete;
  ChannelTable& operator=(const ChannelTable&) = delete;

  // Keeps the function `fn` for the context and answers the id of the channel,
  // 0 where the host cannot keep it. The run of the calls is the one the table
  // was given with `set_run`.
  uint64_t Add(v8::Global<v8::Function> fn,
               scoped_refptr<base::SequencedTaskRunner> runner);

  // The run of one call of this table's channels, on the sequence of the
  // context that made it: the context installs it, and the host of a test its
  // own.
  void set_run(ChannelRunCallback run) { run_ = std::move(run); }

  // The entries this context holds, a dropped one until the close: the tests
  // read it.
  size_t size() const { return entry_li_.size(); }

  // Lets every channel go on the thread of the isolate: the calls that did not
  // run find the flag and drop their descriptors on the sequence, and the
  // functions are reset here.
  void Close(v8::Isolate* isolate);

 private:
  std::shared_ptr<std::atomic<bool>> alive_;
  ChannelRunCallback run_;
  // The entries of the context, a dropped one included: the close resets its
  // function where the drop could not reach the sequence.
  std::vector<ChannelEntryRef> entry_li_;
};

// Posts one call of the channel `id` from any thread. The host takes the
// descriptor on WEB0_PL_OK: it runs on the sequence of the context, and the
// channel or the close of the context drops it once. A closed channel is
// WEB0_PL_ERR_CLOSED, and a context without a sequence WEB0_PL_ERR_STATE.
web0_pl_status_t PostChannel(uint64_t id,
                             const web0_pl_channel_desc_t& desc,
                             const web0_pl_waker_t& waker);

// Lets the channel `id` go from any thread: a queued call finds the flag and
// drops its descriptor on the sequence, once. The function is reset on the
// sequence of the context, or by its close where the sequence is gone. False
// where the process holds no such channel.
bool DropChannel(uint64_t id);

}  // namespace web0

#endif  // WEB0_PLUGIN_CALLBACK_H_
