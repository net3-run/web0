#ifndef WEB0_PLUGIN_HOST_SERVICE_H_
#define WEB0_PLUGIN_HOST_SERVICE_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "web0/include/web0_plugin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/delivery.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/host_channel.h"
#include "web0/plugin/window_op.h"
#include "web0/plugin/window_shape.h"

// The service behind the window group of the plugin ABI (1302).
//
// The plugin calls the host on the thread of its context: a call takes the
// identity of the context, allocates a slot and posts the work to the UI
// thread through HostUi. The UI thread runs the operation and writes its
// result into the slot, then wakes the waker of the plugin; the next poll
// takes the result with `call_take`. Nothing of V8 and nothing of //content
// is called here: the service only knows ids, slots, wakers and task
// runners, which is what lets the tests run it without a browser. The
// detached stores of a message ride through it as shared pointers, which it
// moves and never reads (2002).

namespace web0 {

// Whether a struct of the plugin is the one this ABI reads: the version and the
// length both equal what this header declares.
template <typename T>
constexpr bool Exact(const T& value) {
  return value.abi_version == WEB0_PL_ABI_VERSION &&
         value.struct_size == static_cast<uint32_t>(sizeof(T));
}

// What a call answered.
struct HostResult {
  web0_pl_status_t status = WEB0_PL_OK;
  int32_t code = 0;
  int64_t window_id = 0;
  uint32_t generation = 1;
  uint32_t cap = 0;
  uint64_t subscription = 0;
  HostWindowState state;
  std::string message;
};

// Whether the operation names a shape next to its own capability: a `kSet`
// with shape bits wants `win:shape` next to `win:write`, and a caller that
// lacks either has the whole call refused (1303).
bool WindowOpWantsShape(const WindowOp& op);

// The ask of the close of a window that a subscriber may prevent (1303). The
// UI thread asks; the answer comes on the UI thread too, once every close
// subscriber ran its callback, or two seconds had passed, whichever was
// first: `allowed` is false where one of them prevented the close, and true
// where nobody did, or where the window has no close subscriber at all.
using CloseDecided = AskDone;

// The window a caller of the service speaks for, as the UI thread resolved
// it (1303). `window_id` is 0 where the caller has no live window of its own.
struct HostSender {
  int64_t window_id = 0;
  uint32_t generation = 0;
};

// The UI thread side of the service: the windows, and the policy that says
// who may do what. Every method runs on the UI thread.
class HostUi {
 public:
  HostUi(const HostUi&) = delete;
  HostUi& operator=(const HostUi&) = delete;
  virtual ~HostUi() = default;

  // Whether the caller is on the thread `PostToUi` hands a task to. A task the
  // service plans there runs where it stands, once the service lock is gone
  // (1706).
  virtual bool OnUiThread() const = 0;

  // Posts `task` to the browser UI thread. False where the client is gone.
  virtual bool PostToUi(base::OnceClosure task) = 0;

  // Posts `task` to the browser UI thread, `delay` from now. False where the
  // client is gone: nothing waits for a deadline of a UI thread that is gone.
  virtual bool PostDelayedToUi(base::OnceClosure task, base::TimeDelta delay) = 0;

  // The answer of one operation, once it is done: a write of the bounds is
  // done on a later turn of the loop, where the window landed.
  using Done = base::OnceCallback<void(HostResult)>;

  // Applies `op` and answers its result through `done`: the window it names,
  // the capability check, and the native work. The caller is resolved again
  // here.
  virtual void RunWindowOp(const WindowOp& op, Done done) = 0;

  // Whether `caller` may see the events of the window, which it also answers.
  // False where the caller has no window, or not that one.
  virtual bool CheckWindow(const HostCaller& caller, int64_t window_id) = 0;

  // The window `caller` speaks for, with its generation: who a message of the
  // host channel comes from (1303). 0 where the caller has no live window of
  // its own, which makes the message go nowhere.
  virtual HostSender SenderOf(const HostCaller& caller) = 0;

  // Delivers one message of the startup script to the page of `window_id`:
  // the page whose main frame is live takes the bytes on the thread of its
  // own context (1303, 2002). A window that is gone, and a frame that has not
  // committed, drop it. The message moves in, stores included.
  virtual void SendMessage(int64_t window_id, HostMessage message) = 0;

  // The global keep-alive of the app may have changed (2003): the service
  // calls this from any thread, outside its lock, and the UI side reads
  // `AnyKeepAlive()` on its own thread. The notification carries no value; a
  // state that changed again before the UI ran must not leave a stale answer.
  virtual void KeepAliveChanged() = 0;

 protected:
  HostUi() = default;
};

// The host service of the process: the contexts, the slots of the calls, and
// the subscriptions to the windows. One for the process, on every thread; the
// table is guarded by one lock, and the wake of a call runs outside it.
class HostService {
 public:
  static HostService& Get();

  HostService(const HostService&) = delete;
  HostService& operator=(const HostService&) = delete;

  // The UI side, from before the first context to the end of the client.
  // `SetUi(nullptr)` is the last call the UI side makes: no task of the
  // service reaches a UI object from then on, and the calls that are pending
  // are cancelled.
  void SetUi(HostUi* ui);
  // The capabilities of the platform, as the bits of WEB0_PL_WINCAP_*.
  void PublishCapabilities(uint32_t bits);
  uint32_t Capabilities() const;

  // The life of a context. The id is of the process and never given twice; 0
  // where the service refused the context.
  uint64_t RegisterContext(ContextRecord record);
  // The record of a live context, for the plugin side that keeps it.
  std::shared_ptr<ContextRecord> RecordOf(uint64_t id) const;
  // Cancels every call and drops every subscription of the context, then
  // forgets it. Called on the thread of the context, before its state goes.
  void UnregisterContext(uint64_t id);
  // The identity of a context, as `caller_get` answers it. False where the id
  // names no live context.
  bool CallerOf(uint64_t id, HostCaller* out) const;

  // The keep-alive of a context (2003): one demand added, one given back. The
  // service counts per context and wakes the UI side outside `lock_`; the UI
  // reads `AnyKeepAlive()` there, so a notification that raced another change
  // still lands on the authoritative state. A release of no demand is a no-op,
  // and a context the service does not hold answers WEB0_PL_ERR_CLOSED.
  web0_pl_status_t KeepAliveAdd(uint64_t id);
  web0_pl_status_t KeepAliveRelease(uint64_t id);
  // Whether any context holds a demand right now: the answer the UI side acts
  // on (2003).
  bool AnyKeepAlive() const;

  // One window operation: the slot is allocated, the UI task posted, and the
  // token answered. `call` may be null for the zero waker.
  web0_pl_status_t StartOp(uint64_t context,
                           WindowOp op,
                           const web0_pl_call_t* call,
                           uint64_t* out_token);
  // The result of `token`: WEB0_PL_PENDING keeps the slot, WEB0_PL_OK takes
  // it with `out`, and WEB0_PL_ERR_CLOSED is a slot that was cancelled.
  web0_pl_status_t TakeCall(uint64_t context, uint64_t token, HostResult* out);
  // One take of a drain: the token that was asked, and the answer of the
  // service for it. `result` is set only where `status` is WEB0_PL_OK.
  struct ReadyCall {
    uint64_t token = 0;
    web0_pl_status_t status = WEB0_PL_OK;
    HostResult result;
  };
  // Takes every call of `token_li` that has an answer ready, in one critical
  // section: a drain of N tokens takes the lock once, where a take per token
  // took it N times (2505). A call that still waits stays in the table and
  // names nothing here; a token the service does not hold, and one of another
  // context, come back with the status of a single take. A token named twice
  // in `token_li` is taken once, and its second name answers closed, for the
  // take of the first removed the slot.
  std::vector<ReadyCall> TakeReadyCalls(uint64_t context,
                                        base::span<const uint64_t> token_li);
  void CancelCall(uint64_t context, uint64_t token);

  // One task of the plugin on the UI thread.
  web0_pl_status_t PostUiTask(uint64_t context,
                              const web0_pl_ui_task_t& task,
                              const web0_pl_call_t* call,
                              uint64_t* out_token);

  // Subscribes the context to the events of a window. The subscription answers
  // at once; the UI thread checks the identity afterwards, and a refusal drops
  // the callback data without an event.
  web0_pl_status_t Subscribe(uint64_t context,
                             int64_t window_id,
                             uint32_t kind_mask,
                             const HostEventCallback& cb,
                             uint64_t* out_subscription);
  void Unsubscribe(uint64_t context, uint64_t subscription);
  // The number of subscriptions, for the tests.
  size_t SubscriptionCount() const;

  // The events of the windows, from the UI thread: each goes to the
  // subscriptions of the window, at most one task of a channel in flight, and
  // the closed one removes them after it went out.
  void WindowEvent(int64_t window_id,
                   uint32_t generation,
                   int32_t kind,
                   const HostWindowState& state,
                   std::string title = {});
  void WindowClosed(int64_t window_id, uint32_t generation);

  // Asks the close subscribers of the window, on the UI thread. Answers
  // `allowed` at once, where the window has no subscriber that could prevent
  // the close; otherwise the answer comes on the UI thread once every
  // subscriber ran its callback, or two seconds had passed, whichever was
  // first (1303). The callback of a subscriber takes a function that marks
  // the ask prevented, and one call of it keeps the window.
  void RequestClose(int64_t window_id,
                    uint32_t generation,
                    const HostWindowState& state,
                    CloseDecided done);
  // Marks the close ask `request` prevented; from the thread of the context
  // whose subscriber called it. An ask that was decided already, and one the
  // process does not hold, name nothing.
  static void PreventClose(uint64_t request);

  // The calls of the process that are pending, for the tests.
  size_t CallCount() const;

  // One message of the host channel, from a page or a worker to the startup
  // script (1303). The window the sender speaks for is resolved on the UI
  // thread, from the registration of `context`, never from an argument. False
  // where the ask went nowhere: the service does not hold `context`, the
  // startup script is not there, or the channel is full or over its cap.
  bool PostHostMessage(uint64_t context, HostMessage message);
  // One message of the host channel, from the startup script to the page of
  // `window_id` (1303). Only the context of the startup script may send;
  // false where the ask was refused, the client could not take it, or the
  // messages on their way already fill the channel.
  bool SendToPage(uint64_t context, int64_t window_id, HostMessage message);
  // The page whose main frame is the token takes the message, on the runner
  // of its own context (2002). The UI thread calls this from the send of the
  // startup script, after the checks of the window. False where no live page
  // of the token is there, or its sequence refused the delivery.
  static bool DeliverToPage(uint64_t token_hi,
                            uint64_t token_lo,
                            HostMessage message);
  // The messages of the host channel that wait, for the tests.
  size_t MessageCount() const;
  // The messages to the pages that are on their way to the UI thread, for the
  // tests: zero once the client is gone.
  size_t SendCount() const;

  // The one service of the process. Public only so that the holder of the
  // singleton may make it.
  HostService();
  ~HostService();

 private:
  // The mergeable channels of the events (1605): the kinds of one channel
  // replace each other while one task is in flight, so a callback hears the
  // latest state and no stale one. The table of `event_kind.h` names them.
  static constexpr int kEventChannelCount = EventChannelCount();

  // A task of the service for the UI thread. The plan is made with `lock_`
  // held; `task` is there where the caller is on the UI thread already, and
  // runs outside the lock. An empty task was posted inside the lock, or the
  // UI side refused it.
  struct TaskPlan {
    bool taken = false;
    base::OnceClosure task;
  };

  // The task of `ui_post`, shared with the UI thread: the arbitration of who
  // frees the block is one compare-and-swap of `state`.
  struct UiCall {
    enum State : int { kQueued = 0, kRunning, kDone, kCancelled };
    std::atomic<int> state{kQueued};
    void* data = nullptr;
    web0_pl_ui_run_t run = nullptr;
    web0_pl_drop_t drop = nullptr;
  };

  // The work a cancel owes the threads of the contexts, run after `lock_` is
  // released.
  struct Cancel {
    std::vector<web0_pl_waker_t> wake_li;
    std::vector<std::pair<uint64_t, AskDone>> decided;
    std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>,
                          HostEventCallback>>
        drop_li;
    std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>,
                          std::shared_ptr<UiCall>>>
        ui_li;
  };
  // One slot of a call the UI thread fills. Every read and write of `state`
  // holds `lock_` — the take, the cancel, the complete and the cancel of a
  // shutdown each run under it — so it is a plain field, and the slot moves
  // when the flat table rehashes: no pointer or reference of a Call outlives
  // the critical section that produced it, for the wake and the block of a
  // `ui_post` travel by token and by shared_ptr (2505). There is no
  // cancelled state: the cancel of a call erased the slot in the same
  // critical section that wrote it, so no observer could read it back.
  struct Call {
    enum State : int { kPending = 0, kDone };
    uint64_t context = 0;
    State state = kPending;
    HostResult result;
    web0_pl_waker_t waker = {};
    // The block of a `ui_post`, where the call is one.
    std::shared_ptr<UiCall> ui;
  };

  // One subscription to the events of a window. The latest event of each
  // channel waits here while one task of that channel is in flight; the
  // sequential kinds go one task each, in order (1605).
  struct Subscription {
    uint32_t kind_mask = 0;
    uint64_t context = 0;
    int64_t window_id = 0;
    HostEventCallback cb;
    bool active = false;
    // The window closed: `closed` went out, and no other event follows.
    bool closing = false;
    std::array<HostEvent, kEventChannelCount> latest{};
    std::array<bool, kEventChannelCount> latest_have{};
    // The order of the slot of each channel, and its ticket: a slot the cap
    // dropped still holds its task, which delivers nothing.
    std::array<uint64_t, kEventChannelCount> seq{};
    std::array<DeliveryBudget::Ticket, kEventChannelCount> ticket;
  };

  // One ask of a close the subscribers may prevent (1303).
  struct CloseRequest {
    int64_t window_id = 0;
    uint32_t generation = 0;
    // The state of the window when the ask was made.
    HostWindowState state;
    // The verdict, the prevent of a subscriber, and the subscribers whose
    // callback has not run yet. Under `lock_`.
    PendingAsk ask;
  };

  // One message of the host channel that waits (1303). The entry owns its
  // bytes and its stores from the sender to the receiver, on no thread in
  // between: it is erased on the thread that closes the sender or the
  // receiver, and moved out on the runner of the receiver. The window the
  // sender speaks for is not here: the resolve of the UI thread rides the
  // delivery task, and no thread reads it from the entry in between (2505).
  struct PendingHostMessage {
    DeliveryBudget::Ticket ticket;
    uint64_t sender = 0;
    uint64_t target = 0;
    HostCaller caller;
    std::string channel;
    std::vector<uint8_t> bytes;
    std::vector<std::shared_ptr<v8::BackingStore>> store_li;
  };

  // One message of the startup script on its way to a page (1303): the
  // context that sent it, and the slot it holds until the UI thread ran it.
  struct Send {
    uint64_t context = 0;
    DeliveryBudget::Ticket ticket;
  };

  // Completes the slot `token` with `result`, from the UI thread: the waker of
  // the plugin fires, or a zero waker frees the slot at once.
  static void Complete(uint64_t token, HostResult result);
  // Plans one task for the UI thread, with `lock_` held: the entry of a call
  // and its post are one critical section, so a shutdown that runs between
  // them cannot cancel, drop and then have the post go out. A task the UI side
  // takes inline runs after the lock is released, on the UI thread.
  TaskPlan PlanToUiLocked(base::OnceClosure task);
  // Runs the task of a plan, outside the lock: where the caller is on the UI
  // thread already.
  static void RunTaskPlan(TaskPlan plan);
  // Takes the block of a `ui_post` that never ran: its drop runs here, once,
  // and the block forgets its data.
  static void CancelUiCall(const std::shared_ptr<UiCall>& ui);
  // Drops the block of a `ui_post` that SetUi already marked cancelled: the
  // task is gone for good, and only its data waits for the runner of its
  // context.
  static void DropCancelledUiCall(const std::shared_ptr<UiCall>& ui);
  // Drops the data of a subscription on `runner`, or here where the context
  // has no sequence any more.
  static void DropOnRunner(scoped_refptr<base::SequencedTaskRunner> runner,
                           const HostEventCallback& cb);
  // The check of a new subscription, on the UI thread.
  static void CheckSubscription(uint64_t subscription,
                                HostCaller caller,
                                int64_t window_id);
  // The verdict of the UI thread: activates the subscription, or removes it
  // and drops its data on the thread of its context.
  void SubscriptionChecked(uint64_t subscription, bool allowed);
  // Delivers the event of `channel` the subscription has waiting, on its
  // runner, and counts the task out of the budget (1605).
  static void DeliverEvent(uint64_t subscription, int channel);
  // Delivers one sequential event on the runner of its subscription: the
  // events of a sequential kind never merge and never drop (1605). The ticket
  // counts the task out when it is gone, where it ran or not.
  static void DeliverSequential(uint64_t subscription,
                                HostEvent event,
                                DeliveryBudget::Ticket ticket);
  // Drops the oldest mergeable event of `context`, with `lock_` held: the
  // runtime is at its cap, and the event the oldest task would have delivered
  // is the one that goes (1605). False where every slot is sequential: the
  // new event goes all the same, and the log says the cap has nothing to drop,
  // at most once every few seconds.
  bool DropOldestEventLocked(uint64_t context);
  // Delivers one ask of a close to the subscription, on its runner: the event
  // carries the id of the ask, whose prevent() a subscriber calls. The
  // callback having run is posted back to the UI thread, on the runner of the
  // UI side.
  static void DeliverCloseEvent(uint64_t subscription, uint64_t request);
  // Decides the close ask `request`: the subscribers ran, or the deadline of
  // the ask came, whichever was first. One call, on the UI thread.
  static void DecideClose(uint64_t request);
  // Counts one subscriber whose callback ran, on the UI thread, and decides
  // the ask where it was the last one.
  static void CloseCallbackDone(uint64_t request);
  // Delivers `closed` and lets the subscription go, on its runner.
  static void CloseSubscription(uint64_t subscription);

  // Adds a slot of a call and answers its token, with `lock_` held.
  uint64_t AddCallLocked(uint64_t context, const web0_pl_waker_t& waker);
  // The record of the context `id`, with `lock_` held, and the identity of
  // the caller filled from it: null with `status` saying why where the service
  // cannot take a call of it. `caller` may be null where the entry names no
  // identity.
  const ContextRecord* BeginLocked(uint64_t id,
                                   HostCaller* caller,
                                   web0_pl_status_t* status);
  // Posts `task` for the slot `token` with `lock_` held: the entry and the
  // post are one critical section, and a refused post erases the slot.
  TaskPlan PostCallLocked(uint64_t token, base::OnceClosure task);
  // The UI host of the moment, for a task that runs on the UI thread.
  HostUi* CurrentUi() const;
  // The tasks of the UI thread: one operation of a window, and one closure of
  // the plugin.
  static void RunOpOnUi(uint64_t token, WindowOp op);
  static void RunUiTask(uint64_t token, std::shared_ptr<UiCall> ui);
  // Resolves who sent the message on the UI thread, and posts the delivery to
  // the runner of the startup script. A sender with no live window of its
  // own drops the message (1303).
  static void RouteHostMessage(uint64_t message);
  // Delivers one message on the runner of the startup script (1303): the
  // window the resolve of the UI thread named rides the task.
  static void DeliverHostMessage(uint64_t message, HostSender sender);
  // Hands one message to the V8 side of `record`, on the thread the record
  // runs on: the deliverer reads it there, where a value of the context
  // lives. A context that closed drops it (1303, 2002).
  static void DeliverOnRunner(std::shared_ptr<ContextRecord> record,
                              HostMessage message);
  // Runs one SendMessage of the UI side, where the hub is there (1303).
  static void RunSendOnUi(uint64_t send, int64_t window_id, HostMessage message);
  // Cancels what waits on the context `id`, or on every context where `id` is
  // 0: the calls hear the state of a client that is gone, the subscriptions
  // drop their data on their runner, the close asks decide, and the messages
  // and the sends go. `lock_` is held; the work runs with `Finish`.
  void CancelLocked(uint64_t id, Cancel* out);
  // Runs the work a cancel collected, outside `lock_`.
  static void Finish(Cancel cancel);
  // Forgets one subscription, with `lock_` held: its ticket and its callback
  // data go through `out`. A shutdown posts the drop to the runner of the
  // context; a context that closes drops it where the call runs, its own
  // sequence.
  void CancelSubscriptionLocked(uint64_t subscription, bool post, Cancel* out);
  std::shared_ptr<const ContextRecord> FindContext(uint64_t id) const;
  // Tells the UI side that the keep-alive may have changed, outside `lock_`:
  // the UI reads `AnyKeepAlive()` and lights the source from zero to positive,
  // or puts it out when the count is back at zero.
  static void NotifyKeepAlive();

  mutable base::Lock lock_;
  HostUi* ui_ = nullptr;
  uint32_t cap_ = 0;
  absl::flat_hash_map<uint64_t, std::shared_ptr<ContextRecord>> context_li_;
  // The keep-alive demands of each context (2003): the edge between none and
  // some is what the app hears.
  absl::flat_hash_map<uint64_t, uint32_t> keep_alive_li_;
  absl::flat_hash_map<uint64_t, Call> call_li_;
  EventHub<HostEvent, Subscription> subscription_li_;
  // The asks of a close that wait for their subscribers (1303).
  absl::flat_hash_map<uint64_t, CloseRequest> close_li_;
  // The messages of the host channel that wait: from a sender that is
  // resolving its window on the UI thread, and from one whose delivery is on
  // its way to the runner of the startup script (1303).
  absl::flat_hash_map<uint64_t, PendingHostMessage> msg_li_;
  // The messages of the startup script that wait for the UI thread (1303):
  // their number is the one the cap of the channel keeps.
  absl::flat_hash_map<uint64_t, Send> send_li_;
  // The route of the host channel (1303, 2505): the one startup script of
  // the process, whose registration named a deliverer and a sequence. The
  // client runs one host context at a time — a reload of the dev build stops
  // the run that is up before the next one registers — so one id is the
  // whole route.
  uint64_t host_id_ = 0;
  // The pages whose main frame committed each frame token (2002): the ids of
  // the contexts whose sequence takes the sends of the startup script, the
  // earliest registration first. A same-origin subframe speaks for the token
  // of its top frame too, so a token names several live contexts (2505).
  absl::flat_hash_map<std::pair<uint64_t, uint64_t>, std::vector<uint64_t>>
      page_li_;
  // The budget of the channel of the host (1303): the messages from a page
  // and the ones to a page, each side at its cap.
  scoped_refptr<DeliveryBudget> msg_budget_ =
      base::MakeRefCounted<DeliveryBudget>(kHostMessageInFlightMax);
  scoped_refptr<DeliveryBudget> send_budget_ =
      base::MakeRefCounted<DeliveryBudget>(kHostMessageInFlightMax);
  // The last line about a cap with nothing mergeable to drop, so a page that
  // posts only sequential events does not flood the log.
  base::TimeTicks last_spill_log_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_HOST_SERVICE_H_
