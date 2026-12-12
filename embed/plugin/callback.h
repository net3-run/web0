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
#include "base/synchronization/lock.h"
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

// One channel of a context: the JS function the page handed over, the sequence
// the calls run on, and the calls that wait for it. The function and the run
// belong to the thread of the isolate; a call comes from any thread, so the
// queue of the calls and the flag of the channel are locked.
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
  // The calls queued for the runner, taken by a close or a drop of the channel.
  base::Lock lock;
  std::vector<ChannelTaskRef> task_li;
  bool closed = false;

 private:
  friend class base::RefCountedThreadSafe<ChannelEntry>;
  ~ChannelEntry();
};

using ChannelEntryRef = scoped_refptr<ChannelEntry>;

// The channels of one context, on the thread of its isolate: `Add` keeps a
// function, and `Close` cancels the calls that did not run and lets every
// function go. The registry of the ids is the process-wide one of the module.
class ChannelTable {
 public:
  // `alive` is the flag of the context: the close of it drains the channels
  // that let their function go without a sequence of their own.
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

  // The channels this context holds: the tests read it.
  size_t size() const { return id_li_.size(); }

  // Lets every channel go on the thread of the isolate: the calls that did not
  // run are cancelled with one drop each, and the functions go.
  void Close(v8::Isolate* isolate);

 private:
  std::shared_ptr<std::atomic<bool>> alive_;
  ChannelRunCallback run_;
  std::vector<uint64_t> id_li_;
};

// Posts one call of the channel `id` from any thread. The host takes the
// descriptor on WEB0_PL_OK: it runs on the sequence of the context, and the
// channel or the close of the context drops it once. A closed channel is
// WEB0_PL_ERR_CLOSED, and a context without a sequence WEB0_PL_ERR_STATE.
web0_pl_status_t PostChannel(uint64_t id,
                             const web0_pl_channel_desc_t& desc,
                             const web0_pl_waker_t& waker);

// Lets the channel `id` go from any thread: the calls that did not run are
// cancelled, each with one drop. The function waits for the close of its
// context, the one thread that may reset the global. False where the process
// holds no such channel.
bool DropChannel(uint64_t id);

}  // namespace web0

#endif  // WEB0_PLUGIN_CALLBACK_H_
