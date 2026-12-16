#include "web0/plugin/async_task.h"

#include <atomic>
#include <utility>

#include "absl/container/flat_hash_set.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "web0/plugin/id.h"
#include "web0/plugin/wake_table.h"

namespace web0 {

namespace {

// Lets the allocation of an entry go, once: the plugin frees it, on the thread
// of its context, and no V8 handle and no host call is in reach there.
void DropFuture(FutureEntry& entry) {
  if (entry.closed.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  if (entry.future.drop && entry.future.data) {
    entry.future.drop(entry.future.data);
  }
  entry.future = {};
}

}  // namespace

FutureEntry::FutureEntry() = default;

FutureEntry::~FutureEntry() = default;

AsyncTable::AsyncTable(scoped_refptr<base::SequencedTaskRunner> runner,
                       base::RepeatingCallback<void(FutureEntry&)> poll)
    : runner_(std::move(runner)), poll_(std::move(poll)) {}

AsyncTable::~AsyncTable() {
  // A table goes with its context: a future left is dropped, a queued poll of
  // one sees `closed` and touches nothing.
  Close();
}

uint64_t AsyncTable::Add(const web0_pl_future_t& future) {
  DCHECK(!runner_ || runner_->RunsTasksInCurrentSequence());
  if (closed_) {
    return 0;
  }
  FutureEntryRef entry = base::MakeRefCounted<FutureEntry>();
  entry->id = AllocId(IdKind::kWaker);
  entry->future = future;
  entry->poll = poll_;
  entry->runner = runner_;
  const uint64_t id = entry->id;
  // The ids only grow and are never reused, so the entry takes: the context
  // joins the id of the table only after the wake table names it.
  WakeTable<FutureEntryRef>::Get().Register(id, entry);
  id_li_.insert(id);
  return id;
}

void AsyncTable::Settle(uint64_t id) {
  DCHECK(!runner_ || runner_->RunsTasksInCurrentSequence());
  FutureEntryRef entry;
  if (WakeTable<FutureEntryRef>::Get().Take(id, &entry)) {
    DropFuture(*entry);
  }
  id_li_.erase(id);
}

void AsyncTable::Close() {
  DCHECK(!runner_ || runner_->RunsTasksInCurrentSequence());
  if (closed_) {
    return;
  }
  closed_ = true;
  absl::flat_hash_set<uint64_t> id_li;
  id_li.swap(id_li_);
  for (const uint64_t id : id_li) {
    FutureEntryRef entry;
    if (WakeTable<FutureEntryRef>::Get().Take(id, &entry)) {
      DropFuture(*entry);
    }
  }
}

// static
void AsyncTable::Wake(uint64_t id) {
  WakeTable<FutureEntryRef>::Get().Wake(id, [](FutureEntryRef& entry) {
    if (entry->closed.load(std::memory_order_acquire)) {
      return;
    }
    // One poll task per entry: a wake during a poll posts the next one, and a
    // wake that finds a task posted adds nothing.
    if (entry->posted.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    base::SequencedTaskRunner* runner = entry->runner.get();
    if (!runner) {
      entry->posted.store(false, std::memory_order_release);
      return;
    }
    // The task holds the entry: a close that takes it out of the wake table
    // leaves the reference alive, and the task meets `closed`.
    runner->PostTask(FROM_HERE,
                     base::BindOnce(&AsyncTable::PollPosted, entry));
  });
}

// static
void AsyncTable::PollPosted(FutureEntryRef entry) {
  // Cleared before the poll: a wake of the poll under way posts the next task,
  // so no wake is lost.
  entry->posted.store(false, std::memory_order_release);
  if (entry->closed.load(std::memory_order_acquire) || !entry->poll) {
    return;
  }
  entry->poll.Run(*entry);
}

BlockingTask::BlockingTask(const web0_pl_blocking_desc_t& desc) : desc_(desc) {}

BlockingTask::~BlockingTask() {
  // A task the pool never ran, cut by the shutdown of the process: the
  // allocation frees here instead.
  Drop();
}

void BlockingTask::Run() {
  if (desc_.run) {
    desc_.run(desc_.data);
  }
  Drop();
}

void BlockingTask::Abandon() {
  if (dropped_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  // The block goes back to the plugin: the host drops nothing.
  desc_ = {};
}

void BlockingTask::Drop() {
  if (dropped_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  if (desc_.drop && desc_.data) {
    desc_.drop(desc_.data);
  }
  // A task that outlives the block, a leaked one among them, drops nothing.
  desc_ = {};
}

}  // namespace web0
