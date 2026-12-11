#include "web0/plugin/async_task.h"

#include <atomic>
#include <map>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

namespace web0 {

namespace {

// The wakers of the process, by id: a waker names an entry of any context, so
// the lookup of one is a call from any thread under one lock.
struct WakerRegistry {
  base::Lock lock;
  std::map<uint64_t, FutureEntryRef> entry_li;
};

WakerRegistry& Wakers() {
  static base::NoDestructor<WakerRegistry> registry;
  return *registry;
}

// The ids of the process, from 1: 0 is no waker. An id is never given twice,
// so it names one entry for its whole life: a waker that fires late finds no
// entry or the one of another future, never a freed block. The counter only
// turns over past 2^64 ids, which no process reaches.
uint64_t NextId() {
  static std::atomic<uint64_t> next{1};
  uint64_t id = next.fetch_add(1, std::memory_order_relaxed);
  if (id == 0) {
    id = next.fetch_add(1, std::memory_order_relaxed);
  }
  return id;
}

// The entry of `id`, where it is pending still.
FutureEntryRef Find(uint64_t id) {
  WakerRegistry& registry = Wakers();
  base::AutoLock lock(registry.lock);
  const auto at = registry.entry_li.find(id);
  return at == registry.entry_li.end() ? FutureEntryRef() : at->second;
}

// Takes the entry of `id` out of the wake table.
FutureEntryRef Take(uint64_t id) {
  WakerRegistry& registry = Wakers();
  base::AutoLock lock(registry.lock);
  const auto at = registry.entry_li.find(id);
  if (at == registry.entry_li.end()) {
    return FutureEntryRef();
  }
  FutureEntryRef entry = std::move(at->second);
  registry.entry_li.erase(at);
  return entry;
}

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
  entry->id = NextId();
  entry->future = future;
  entry->poll = poll_;
  entry->runner = runner_;
  const uint64_t id = entry->id;
  bool added = false;
  {
    WakerRegistry& registry = Wakers();
    base::AutoLock lock(registry.lock);
    // The ids only grow and are never reused, so the entry takes: the context
    // joins the id of the table only after the wake table names it.
    added = registry.entry_li.emplace(id, entry).second;
  }
  DCHECK(added);
  if (!added) {
    return 0;
  }
  id_li_.insert(id);
  return id;
}

void AsyncTable::Settle(uint64_t id) {
  DCHECK(!runner_ || runner_->RunsTasksInCurrentSequence());
  if (FutureEntryRef entry = Take(id)) {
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
  std::set<uint64_t> id_li;
  id_li.swap(id_li_);
  for (const uint64_t id : id_li) {
    if (FutureEntryRef entry = Take(id)) {
      DropFuture(*entry);
    }
  }
}

// static
void AsyncTable::Wake(uint64_t id) {
  FutureEntryRef entry = Find(id);
  if (!entry || entry->closed.load(std::memory_order_acquire)) {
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
                   base::BindOnce(&AsyncTable::PollPosted, std::move(entry)));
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

void BlockingTask::DropNow() {
  Drop();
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
