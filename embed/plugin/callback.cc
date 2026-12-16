#include "web0/plugin/callback.h"

#include <atomic>
#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "v8/include/v8-isolate.h"
#include "web0/plugin/id.h"
#include "web0/plugin/wake_table.h"

namespace web0 {

namespace {

// Resets the function of a channel on the sequence of its context, after the
// calls queued before the drop: the one thread that may reset a global.
void ResetChannelFn(ChannelEntryRef entry) {
  entry->fn.Reset();
}

// The run of one call, on the sequence of the context: the channel or the
// context may have gone in between, and the task drops its descriptor then.
void RunChannelTask(ChannelEntryRef entry,
                    ChannelTaskRef task,
                    web0_pl_waker_t waker) {
  const std::shared_ptr<std::atomic<bool>> alive = entry->alive;
  if (entry->closed.load(std::memory_order_acquire) || !alive ||
      !alive->load(std::memory_order_acquire) || !entry->run) {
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
  entry->id = AllocId(IdKind::kChannel);
  entry->runner = std::move(runner);
  entry->alive = alive_;
  entry->fn = std::move(fn);
  entry->run = run_;
  const uint64_t id = entry->id;
  // The ids only grow and are never reused, so the entry takes.
  WakeTable<ChannelEntryRef>::Get().Register(id, entry);
  entry_li_.push_back(std::move(entry));
  return id;
}

void ChannelTable::Close(v8::Isolate* isolate) {
  DCHECK(!isolate || isolate->IsCurrent());
  std::vector<ChannelEntryRef> entry_li;
  entry_li.swap(entry_li_);
  for (ChannelEntryRef& entry : entry_li) {
    ChannelEntryRef gone;
    WakeTable<ChannelEntryRef>::Get().Take(entry->id, &gone);
    // The calls that did not run find the flag and drop their descriptors on
    // the sequence; the function goes here, the one thread that resets it.
    entry->closed.store(true, std::memory_order_release);
    entry->fn.Reset();
  }
}

web0_pl_status_t PostChannel(uint64_t id,
                             const web0_pl_channel_desc_t& desc,
                             const web0_pl_waker_t& waker) {
  ChannelEntryRef entry;
  if (!WakeTable<ChannelEntryRef>::Get().Find(id, &entry)) {
    return WEB0_PL_ERR_CLOSED;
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
  if (entry->closed.load(std::memory_order_acquire)) {
    return WEB0_PL_ERR_CLOSED;
  }
  ChannelTaskRef task = base::MakeRefCounted<ChannelTask>(desc);
  if (!entry->runner->PostTask(
          FROM_HERE, base::BindOnce(&RunChannelTask, entry, task, waker))) {
    // The sequence is gone. The call never runs and no other task holds the
    // descriptor: it goes back to the plugin, which frees it where it posted
    // the call, as no thread of the context would run the drop. A channel the
    // close took in between answers closed.
    task->Abandon();
    return entry->closed.load(std::memory_order_acquire) ? WEB0_PL_ERR_CLOSED
                                                         : WEB0_PL_ERR_STATE;
  }
  return WEB0_PL_OK;
}

bool DropChannel(uint64_t id) {
  ChannelEntryRef entry;
  if (!WakeTable<ChannelEntryRef>::Get().Take(id, &entry)) {
    return false;
  }
  entry->closed.store(true, std::memory_order_release);
  // The function goes on the sequence of the isolate, after the calls queued
  // before the drop; where the sequence is gone, the close of the context
  // resets it, as the table holds the entry until then.
  if (entry->runner) {
    entry->runner->PostTask(FROM_HERE,
                            base::BindOnce(&ResetChannelFn, entry));
  }
  return true;
}

}  // namespace web0
