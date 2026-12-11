#include "web0/plugin/callback.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "v8/include/v8-isolate.h"

namespace web0 {

namespace {

// The channels of the process, by id: a call names one entry from any thread,
// so the lookup is a call under one lock.
struct ChannelRegistry {
  base::Lock lock;
  std::map<uint64_t, ChannelEntryRef> entry_li;
};

ChannelRegistry& Channels() {
  static base::NoDestructor<ChannelRegistry> registry;
  return *registry;
}

// The channels the close of a context resets, by the flag of that context: a
// channel that let its function go keeps it until the close, the one thread
// that may reset a global. The list holds the entry, so no `Global` is
// destroyed on another thread before the close.
struct RetiredChannelLi {
  base::Lock lock;
  std::vector<ChannelEntryRef> entry_li;
};

RetiredChannelLi& RetiredChannels() {
  static base::NoDestructor<RetiredChannelLi> retired;
  return *retired;
}

// The ids of the process, from 1: 0 is no channel. An id is never given twice,
// so a late call finds no channel or the one of another, never a freed entry.
uint64_t NextChannelId() {
  static std::atomic<uint64_t> next{1};
  uint64_t id = next.fetch_add(1, std::memory_order_relaxed);
  if (id == 0) {
    id = next.fetch_add(1, std::memory_order_relaxed);
  }
  return id;
}

// Takes the entry of `id` out of the registry.
ChannelEntryRef TakeChannel(uint64_t id) {
  ChannelRegistry& registry = Channels();
  base::AutoLock lock(registry.lock);
  const auto at = registry.entry_li.find(id);
  if (at == registry.entry_li.end()) {
    return ChannelEntryRef();
  }
  ChannelEntryRef entry = std::move(at->second);
  registry.entry_li.erase(at);
  return entry;
}

// Cancels the calls of a channel that wait for their runner, each with exactly
// one drop.
void CancelQueued(ChannelEntry& entry) {
  std::vector<ChannelTaskRef> task_li;
  {
    base::AutoLock lock(entry.lock);
    task_li.swap(entry.task_li);
  }
  for (ChannelTaskRef& task : task_li) {
    task->Cancel();
  }
}

// Takes the task `task` out of the queue of its channel, where a close did not
// take it first. False where the queue no longer holds it, so the host already
// owns the descriptor.
bool Unqueue(ChannelEntry& entry, const ChannelTaskRef& task) {
  base::AutoLock lock(entry.lock);
  const auto at = std::remove_if(
      entry.task_li.begin(), entry.task_li.end(),
      [&task](const ChannelTaskRef& queued) {
        return queued.get() == task.get();
      });
  if (at == entry.task_li.end()) {
    return false;
  }
  entry.task_li.erase(at, entry.task_li.end());
  return true;
}

// The function of a channel waits for the close of its context: this task
// cancels the calls that did not run, and touches no `Global`.
void CancelOnRunner(ChannelEntryRef entry) {
  CancelQueued(*entry);
}

// The run of one call, on the sequence of the context: the channel or the
// context may have gone in between, and the task drops its descriptor then.
void RunChannelTask(ChannelEntryRef entry,
                    ChannelTaskRef task,
                    web0_pl_waker_t waker) {
  bool closed = false;
  {
    base::AutoLock lock(entry->lock);
    entry->task_li.erase(
        std::remove_if(entry->task_li.begin(), entry->task_li.end(),
                       [&task](const ChannelTaskRef& queued) {
                         return queued.get() == task.get();
                       }),
        entry->task_li.end());
    closed = entry->closed;
  }
  const std::shared_ptr<std::atomic<bool>> alive = entry->alive;
  if (closed || !alive || !alive->load(std::memory_order_acquire) ||
      !entry->run) {
    task->Cancel();
    return;
  }
  entry->run.Run(*entry, *task);
  // The plugin asked to hear of the run: the wake names its future, and one of
  // a context that closed under the run is a no-op.
  if (waker.wake) {
    waker.wake(waker.ctx);
  }
}

// Lets the function of a channel go at the close of its context, on the thread
// of the isolate: the one place a `Global` is reset.
void ResetOnClose(ChannelEntry& entry) {
  CancelQueued(entry);
  entry.fn.Reset();
}

}  // namespace

ChannelTask::ChannelTask(const web0_pl_channel_desc_t& desc)
    : desc_(desc), state_(kQueued) {}

ChannelTask::~ChannelTask() {
  // A call the host never ran nor cancelled, cut by a shutdown: the descriptor
  // frees here instead.
  if (state_.load(std::memory_order_acquire) == kQueued) {
    Drop();
  }
}

web0_pl_status_t ChannelTask::Run(web0_pl_env_t env, web0_pl_value_t fn) {
  int expected = kQueued;
  if (!state_.compare_exchange_strong(expected, kRunning,
                                      std::memory_order_acq_rel)) {
    return WEB0_PL_ERR_CLOSED;
  }
  const web0_pl_status_t status =
      desc_.run ? desc_.run(env, fn, desc_.data) : WEB0_PL_ERR_ARG;
  state_.store(kDone, std::memory_order_release);
  Drop();
  return status;
}

void ChannelTask::Cancel() {
  int expected = kQueued;
  if (!state_.compare_exchange_strong(expected, kCancelled,
                                      std::memory_order_acq_rel)) {
    return;
  }
  Drop();
}

void ChannelTask::Abandon() {
  int expected = kQueued;
  if (!state_.compare_exchange_strong(expected, kCancelled,
                                      std::memory_order_acq_rel)) {
    return;
  }
  // The descriptor goes back to the plugin with the status: the host clears it
  // without a drop.
  desc_ = {};
}

void ChannelTask::Drop() {
  // The descriptor carries a drop: the contract of the ABI says so, and data is
  // the whole allocation of the plugin, null or not.
  if (desc_.drop) {
    desc_.drop(desc_.data);
  }
  // A task that outlives the descriptor, a leaked one among them, drops nothing.
  desc_ = {};
}

ChannelEntry::ChannelEntry() = default;

ChannelEntry::~ChannelEntry() {
  // The close of the context reset the function: a global left here would be
  // destroyed on the thread that let the last reference go.
  DCHECK(fn.IsEmpty());
}

ChannelTable::ChannelTable(std::shared_ptr<std::atomic<bool>> alive)
    : alive_(std::move(alive)) {}

ChannelTable::~ChannelTable() = default;

uint64_t ChannelTable::Add(v8::Global<v8::Function> fn,
                           scoped_refptr<base::SequencedTaskRunner> runner) {
  // A channel without a run is no channel. The function may be empty where the
  // run brings its own, as the host of a test does.
  if (!run_) {
    return 0;
  }
  ChannelEntryRef entry = base::MakeRefCounted<ChannelEntry>();
  entry->id = NextChannelId();
  entry->runner = std::move(runner);
  entry->alive = alive_;
  entry->fn = std::move(fn);
  entry->run = run_;
  const uint64_t id = entry->id;
  {
    ChannelRegistry& registry = Channels();
    base::AutoLock lock(registry.lock);
    // The ids only grow and are never reused, so the entry takes.
    if (!registry.entry_li.emplace(id, entry).second) {
      entry->fn.Reset();
      return 0;
    }
  }
  id_li_.push_back(id);
  return id;
}

void ChannelTable::Close(v8::Isolate* isolate) {
  DCHECK(!isolate || isolate->IsCurrent());
  std::vector<uint64_t> id_li;
  id_li.swap(id_li_);
  for (const uint64_t id : id_li) {
    ChannelEntryRef entry = TakeChannel(id);
    if (!entry) {
      continue;
    }
    {
      base::AutoLock lock(entry->lock);
      entry->closed = true;
    }
    // The calls that did not run drop their descriptors here, on the thread of
    // the context, before the state of the plugin goes.
    ResetOnClose(*entry);
  }
  // A channel that let its function go kept it for this close, the one thread
  // that may reset it.
  RetiredChannelLi& retired = RetiredChannels();
  std::vector<ChannelEntryRef> drained;
  {
    base::AutoLock lock(retired.lock);
    auto at = retired.entry_li.begin();
    while (at != retired.entry_li.end()) {
      if ((*at)->alive == alive_) {
        drained.push_back(std::move(*at));
        at = retired.entry_li.erase(at);
      } else {
        ++at;
      }
    }
  }
  for (ChannelEntryRef& entry : drained) {
    ResetOnClose(*entry);
  }
}

web0_pl_status_t PostChannel(uint64_t id,
                             const web0_pl_channel_desc_t& desc,
                             const web0_pl_waker_t& waker) {
  ChannelEntryRef entry;
  {
    ChannelRegistry& registry = Channels();
    base::AutoLock lock(registry.lock);
    const auto at = registry.entry_li.find(id);
    if (at == registry.entry_li.end()) {
      return WEB0_PL_ERR_CLOSED;
    }
    entry = at->second;
  }
  const std::shared_ptr<std::atomic<bool>> alive = entry->alive;
  if (!alive || !alive->load(std::memory_order_acquire)) {
    return WEB0_PL_ERR_CLOSED;
  }
  // A context without a sequence waits for nothing: the plugin keeps the
  // descriptor, and no thread will run it.
  if (!entry->runner) {
    return WEB0_PL_ERR_STATE;
  }
  ChannelTaskRef task = base::MakeRefCounted<ChannelTask>(desc);
  {
    base::AutoLock lock(entry->lock);
    if (entry->closed) {
      return WEB0_PL_ERR_CLOSED;
    }
    entry->task_li.push_back(task);
  }
  const bool posted = entry->runner->PostTask(
      FROM_HERE, base::BindOnce(&RunChannelTask, entry, task, waker));
  if (!posted) {
    // The sequence is gone. A close may have taken the call in between: then
    // the host owns the descriptor and drops it once, and the call ran as far
    // as the plugin can hear. Else the descriptor is the plugin's again with
    // the status.
    if (!Unqueue(*entry, task)) {
      return WEB0_PL_OK;
    }
    task->Abandon();
    return WEB0_PL_ERR_STATE;
  }
  return WEB0_PL_OK;
}

bool DropChannel(uint64_t id) {
  ChannelEntryRef entry = TakeChannel(id);
  if (!entry) {
    return false;
  }
  {
    base::AutoLock lock(entry->lock);
    entry->closed = true;
  }
  // The function is reset by the close of the context alone: the entry waits
  // there, so the global outlives no thread that may not touch it. The calls
  // that did not run drop their descriptors on the sequence, where a sequence
  // is; a context without one has none queued.
  {
    RetiredChannelLi& retired = RetiredChannels();
    base::AutoLock lock(retired.lock);
    retired.entry_li.push_back(entry);
  }
  if (!entry->runner) {
    CancelQueued(*entry);
    return true;
  }
  if (!entry->runner->PostTask(FROM_HERE,
                               base::BindOnce(&CancelOnRunner, entry))) {
    // The sequence is gone: the calls that did not run drop here, and the
    // function waits for the close.
    CancelQueued(*entry);
  }
  return true;
}

}  // namespace web0
