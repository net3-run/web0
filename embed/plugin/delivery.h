#ifndef WEB0_PLUGIN_DELIVERY_H_
#define WEB0_PLUGIN_DELIVERY_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "ui/gfx/geometry/rect.h"
#include "web0/include/web0_plugin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/window_op.h"

namespace v8 {

class BackingStore;

}  // namespace v8

// The delivery primitives of the host: the budget a context spends on what it
// hands to another thread, the coalesced write of a window, the sink and the
// hub of the events, and the ask one side waits an answer for. The app events
// of the startup script and the events of the windows share them.
namespace web0 {

// The deadline of an ask: the first verdict, of the script, of a subscriber,
// or of this deadline, wins (1303, 1604).
inline constexpr base::TimeDelta kAskTimeout = base::Seconds(2);

// The most mergeable event deliveries one runtime may have queued at once
// (1605), across windows and channels. A slot the cap dropped still holds a
// task that runs and delivers nothing, so it does not count here.
inline constexpr size_t kEventDeliverMax = 4096;

// The waiter of a coalesced write: whether it landed, and the content area the
// window answered with.
using WriteDone = base::OnceCallback<void(bool ok, const gfx::Rect& bounds)>;

// The callback of a close ask, once it is decided: false where a subscriber
// prevented the close (1303).
using AskDone = base::OnceCallback<void(bool allowed)>;

// What one context spends on the work it hands to another thread: the events
// of a runtime, or the messages to the pages. A ticket counts one slot in
// flight; the cap counts the slots that are not dropped.
class DeliveryBudget : public base::RefCountedThreadSafe<DeliveryBudget> {
 public:
  // One reservation of the budget: the slot is counted until the ticket goes,
  // or until it is marked dropped.
  class Ticket {
   public:
    Ticket();
    Ticket(const Ticket&) = delete;
    Ticket& operator=(const Ticket&) = delete;
    Ticket(Ticket&& other) noexcept;
    Ticket& operator=(Ticket&& other) noexcept;
    ~Ticket();

    // The slot this ticket counts was dropped by the cap: its task delivers
    // nothing, and the cap no longer counts it.
    void MarkDropped();
    // The dropped slot carries a newer event again, and counts as in flight.
    void Revive();
    // Counts the slot out now. A ticket that holds nothing does nothing.
    void Reset();

    bool active() const { return budget_ != nullptr; }
    bool dropped() const { return dropped_; }

   private:
    friend class DeliveryBudget;
    scoped_refptr<DeliveryBudget> budget_;
    bool dropped_ = false;
  };

  explicit DeliveryBudget(size_t cap = kEventDeliverMax);

  // Counts one slot in flight. False where the budget is at its cap: a
  // mergeable event then drops the oldest one, and reserves again.
  bool TryReserve(Ticket* out);
  // Counts one slot in flight, past the cap: an event goes when the cap found
  // nothing mergeable to drop.
  void Reserve(Ticket* out);

  // The slots in flight, and of them the ones the cap dropped.
  size_t in_flight() const {
    return in_flight_.load(std::memory_order_acquire);
  }
  size_t dropped() const { return dropped_.load(std::memory_order_acquire); }

 private:
  friend class base::RefCountedThreadSafe<DeliveryBudget>;
  ~DeliveryBudget();

  const size_t cap_;
  std::atomic<size_t> in_flight_{0};
  std::atomic<size_t> dropped_{0};
};

// The side of a context that hears what the host delivers: its sequence, the
// flag of its life, and the deliverer that enters the V8 side of it.
template <typename Callback, typename Payload>
struct EventSink {
  scoped_refptr<base::SequencedTaskRunner> runner;
  std::shared_ptr<std::atomic<bool>> alive =
      std::make_shared<std::atomic<bool>>(true);
  void* dispatch = nullptr;
  void (*deliver)(void* dispatch, const Callback& cb, const Payload& payload) =
      nullptr;
};

// Delivers one callback where the caller stands, as the deliverer of the sink
// does. False where the context stopped, or has no deliverer.
template <typename Callback, typename Payload>
bool SendOnSink(const EventSink<Callback, Payload>& sink,
                const Callback& cb,
                const Payload& payload) {
  if (!sink.deliver || !sink.alive->load(std::memory_order_acquire)) {
    return false;
  }
  sink.deliver(sink.dispatch, cb, payload);
  return true;
}

// The subscriptions of one hub, by the id of the process. The owner guards it
// with the lock of its own tables: the hub keeps no lock, so one traversal of
// a publish is one critical section of the owner. An entry names the mask of
// its subscription as `kind_mask`.
template <typename Payload, typename Entry>
class EventHub {
 public:
  void Add(uint64_t id, Entry entry) {
    entry_li_.emplace(id, std::move(entry));
  }
  Entry* Find(uint64_t id) {
    const auto at = entry_li_.find(id);
    return at == entry_li_.end() ? nullptr : &at->second;
  }
  bool Remove(uint64_t id) { return entry_li_.erase(id) != 0; }
  size_t size() const { return entry_li_.size(); }

  absl::flat_hash_map<uint64_t, Entry>& entry_li() { return entry_li_; }
  const absl::flat_hash_map<uint64_t, Entry>& entry_li() const {
    return entry_li_;
  }

  // One traversal: every entry whose mask covers `bit` hears the payload, and
  // `visit` may change the state of its own entry. True where anyone heard it.
  template <typename Visit>
  bool Publish(uint32_t bit, const Payload& payload, Visit visit) {
    bool heard = false;
    for (auto& [id, entry] : entry_li_) {
      if ((entry.kind_mask & bit) == 0) {
        continue;
      }
      heard = true;
      visit(id, entry, payload);
    }
    return heard;
  }

  // The same traversal for a hub whose payload is made per entry, or that only
  // needs the subscriptions that cover the bit.
  template <typename Visit>
  bool Publish(uint32_t bit, Visit visit) {
    bool heard = false;
    for (auto& [id, entry] : entry_li_) {
      if ((entry.kind_mask & bit) == 0) {
        continue;
      }
      heard = true;
      visit(id, entry);
    }
    return heard;
  }

 private:
  absl::flat_hash_map<uint64_t, Entry> entry_li_;
};

// One ask a side waits the answer for: the `before_quit` or the `new_window`
// of the script, or the close of a window its subscribers may prevent. The
// first verdict wins, whether it came from the answer, from a prevent, or from
// the deadline.
class PendingAsk {
 public:
  PendingAsk();
  PendingAsk(PendingAsk&& other);
  PendingAsk& operator=(PendingAsk&& other);
  ~PendingAsk();

  // kPending: nobody answered. kOpen: a yes. kBlocked: a no, or a prevent.
  // kTimedOut: the deadline came first.
  enum class State { kPending, kOpen, kBlocked, kTimedOut };

  State state() const { return state_; }

  // The answer of the script: true where this call was the first verdict.
  bool Answer(bool open);
  // A subscriber kept the window. False where a verdict was already in.
  bool Prevent();
  // The deadline came first. False where a verdict was already in.
  bool Timeout();

  // A close ask counts the subscribers whose callback has not reported back.
  void AddPending() { ++pending_; }
  size_t pending() const { return pending_; }
  // One subscriber reported back: true where it was the last one.
  bool CallbackDone() { return pending_ > 0 && --pending_ == 0; }

  bool prevented() const { return prevented_; }
  bool decided() const { return decided_; }

  // The verdict of a close ask, taken once: `allowed` is the answer, and the
  // callback leaves with it. False where the ask was decided already.
  bool Decide(bool* allowed, AskDone* out);

  // The callback of a close ask, where the ask is one.
  AskDone done;

 private:
  State state_ = State::kPending;
  size_t pending_ = 0;
  bool prevented_ = false;
  bool decided_ = false;
};

// The asks of one side, by the id of the ask. The owner gives the id, so one
// id space serves the app events and the window events alike.
class AskTable {
 public:
  AskTable();
  AskTable(AskTable&& other);
  AskTable& operator=(AskTable&& other);
  ~AskTable();

  // Opens a pending ask under `id`: a no-op where one is there already. The
  // table is flat, so no pointer of it outlives the next open.
  void Open(uint64_t id) { ask_li_.try_emplace(id); }
  PendingAsk* Find(uint64_t id);
  bool Answer(uint64_t id, bool open);
  bool Timeout(uint64_t id);
  std::optional<PendingAsk::State> State(uint64_t id) const;
  bool Close(uint64_t id) { return ask_li_.erase(id) != 0; }
  void Clear() { ask_li_.clear(); }

 private:
  absl::flat_hash_map<uint64_t, PendingAsk> ask_li_;
};

// One kind of write of a window, coalesced over a turn of the loop: the last
// value of the turn wins, the turn is applied once, and every waiter hears
// where the window landed (1301, 1302). The state is pure: the caller posts
// the turn and applies the value.
template <typename T>
class CoalescedWrite {
 public:
  using Done = WriteDone;

  // Adds the value of this turn and its waiter. True where the caller must
  // post the turn: the first write of a turn.
  bool Add(T value, Done done) {
    value_ = std::move(value);
    if (done) {
      waiters_.push_back(std::move(done));
    }
    if (posted_) {
      return false;
    }
    posted_ = true;
    return true;
  }

  const T& value() const { return value_; }

  // The waiters of the turn, and the turn ready for the next one.
  std::vector<Done> TakeWaiters() {
    posted_ = false;
    return std::move(waiters_);
  }

  // Answers every waiter with where the window landed, or that it was gone.
  // Each waiter runs exactly once.
  static void Answer(std::vector<Done> waiters,
                     bool ok,
                     const gfx::Rect& bounds) {
    for (Done& done : waiters) {
      std::move(done).Run(ok, bounds);
    }
  }

 private:
  bool posted_ = false;
  T value_{};
  std::vector<Done> waiters_;
};

// The coalesced writes of a window manager, by the id of the window: one queue
// per kind of write, with the same turn and the same answer.
template <typename T>
class WriteQueue {
 public:
  // Adds the value of this turn. True where the caller must post the turn.
  bool Add(int64_t id, T value, WriteDone done) {
    return write_li_[id].Add(std::move(value), std::move(done));
  }

  // Applies the last value of the turn: `apply(value, read_back, &landed)`
  // returns false where the window is gone. Every waiter hears the answer
  // once, and `landed` only where one of them waits for it.
  template <typename Apply>
  void Flush(int64_t id, Apply apply) {
    const auto at = write_li_.find(id);
    if (at == write_li_.end()) {
      return;
    }
    const T value = at->second.value();
    // The turn goes to its waiters before the apply: a write that comes while
    // this one runs posts the next turn.
    std::vector<WriteDone> waiters = at->second.TakeWaiters();
    gfx::Rect landed;
    const bool ok = apply(value, !waiters.empty(), &landed);
    if (!ok) {
      write_li_.erase(at);
    }
    CoalescedWrite<T>::Answer(std::move(waiters), ok, landed);
  }

  // Forgets every turn: the manager is going, and no waiter hears anything.
  void Clear() { write_li_.clear(); }

  // Answers every waiter of a window that is gone, and forgets the queue.
  void Cancel(int64_t id) {
    const auto at = write_li_.find(id);
    if (at == write_li_.end()) {
      return;
    }
    std::vector<WriteDone> waiters = at->second.TakeWaiters();
    write_li_.erase(at);
    CoalescedWrite<T>::Answer(std::move(waiters), false, gfx::Rect());
  }

 private:
  absl::flat_hash_map<int64_t, CoalescedWrite<T>> write_li_;
};

// What a window is doing, as a snapshot of the UI thread.
struct HostWindowState {
  HostRect bounds;
  int32_t show = WEB0_PL_SHOW_NORMAL;
  int32_t on_top = 0;
  int32_t focused = 0;
};

// The callback of a subscription, with the data the host drops once.
struct HostEventCallback {
  void* data = nullptr;
  web0_pl_event_cb_t call = nullptr;
  web0_pl_drop_t drop = nullptr;
};

// One event of a window, as the UI thread made it. `title` is the new text of
// the title bar where the kind is one of a title; `request` names the close
// ask the event belongs to, where the kind is a close and the subscriber may
// prevent it.
struct HostEvent {
  int32_t kind = WEB0_PL_EVENT_MOVED;
  int64_t window_id = 0;
  uint32_t generation = 1;
  HostWindowState state;
  std::string title;
  uint64_t request = 0;
};

// One message between a page and the startup script (1303, 2002): who sent
// it, and what it says. The bytes are a value the sender serialized with the
// structured clone of V8; the receiver deserializes them on its own thread.
// The stores are the ArrayBuffers the sender detached, one per transfer id of
// the bytes: the receiver rebuilds each one over its store, so the memory
// crosses once and no copy of it rides the wire. The service moves them and
// reads nothing of them.
struct HostMessage {
  // The window the sender speaks for, 0 where it has none (a worker of an
  // origin whose window went away).
  int64_t window_id = 0;
  uint32_t generation = 0;
  std::string channel;
  std::vector<uint8_t> bytes;
  std::vector<std::shared_ptr<v8::BackingStore>> store_li;
};

// The bytes a message costs the channel: the ones of the wire and the ones
// of the stores it moves, the one number the caps of the channel check
// (2002). It lives in the one file of the delivery that names the type of
// the stores, so a header of the channel stays free of the V8 headers.
size_t MessageBytes(const HostMessage& message);

// The V8 side of the context of the startup script: it delivers one message
// of the host channel on the runner of the context. `dispatch` is the
// receiver's own state, which the service never reads.
using HostMessageDeliverFn = void (*)(void* dispatch,
                                      const HostMessage& message);

// The one record of a context: what the plugin side knows of it, and what the
// host service knows of it, in one place. The plugin context keeps it alive
// across its registration, so the fields of a context that closed stay
// readable.
struct ContextRecord {
  // The id of the process, from the registration; 0 before it.
  uint64_t id = 0;
  CallerKind kind = CallerKind::kHost;
  std::string origin;
  uint64_t token_hi = 0;
  uint64_t token_lo = 0;
  // The side of the context that hears what the host delivers: its sequence,
  // the flag of its life, and the deliverer that enters its V8 side (1302).
  EventSink<HostEventCallback, HostEvent> sink;
  // The receiver of the messages of the host channel (1303, 2002): the
  // PluginContext of every kind sets it, and the service only hands a message
  // to the kind a direction names — the startup script for the posts of the
  // pages, the page of the token for the sends of the script.
  HostMessageDeliverFn msg_deliver = nullptr;
  // The events and the messages of the context that wait: the one budget of
  // the context (1605).
  scoped_refptr<DeliveryBudget> budget = base::MakeRefCounted<DeliveryBudget>();
  // Set on the sequence of the context, by the close of its plugin side: the
  // other flag the runner reads, where `sink.alive` is the one every thread
  // reads.
  bool closed = false;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_DELIVERY_H_
