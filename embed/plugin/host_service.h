#ifndef WEB0_PLUGIN_HOST_SERVICE_H_
#define WEB0_PLUGIN_HOST_SERVICE_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "web0/include/web0_plugin.h"

// The service behind the window group of the plugin ABI (1302).
//
// The plugin calls the host on the thread of its context: a call takes the
// identity of the context, allocates a slot and posts the work to the UI
// thread through HostUi. The UI thread runs the operation and writes its
// result into the slot, then wakes the waker of the plugin; the next poll
// takes the result with `call_take`. Nothing of V8 and nothing of //content
// is here: the service only knows ids, slots, wakers and task runners, which
// is what lets the tests run it without a browser.

namespace web0 {

// Whether the structs a plugin hands a window call are ones this ABI reads:
// the same major version, and long enough for the fields the call names. A
// short struct answers WEB0_PL_ERR_ABI, never a field read past its bytes.
bool CallerStructOkay(const web0_pl_caller_t* caller);
bool CallStructOkay(const web0_pl_call_t* call);
bool ResultStructOkay(const web0_pl_result_t* result);

// Every shape bit this ABI names.
inline constexpr uint32_t kShapeAll =
    WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT | WEB0_PL_SHAPE_ON_TOP |
    WEB0_PL_SHAPE_FULLSCREEN | WEB0_PL_SHAPE_RESIZABLE |
    WEB0_PL_SHAPE_DECORATED | WEB0_PL_SHAPE_ACCEPT_EVENTS |
    WEB0_PL_SHAPE_FORWARD_MOUSE | WEB0_PL_SHAPE_FOCUSABLE;

// Whether every shape bit `shape` and `shape_have` name is one of this ABI:
// false for a bit it does not name, which is ERR_ARG and never a quiet drop.
bool ShapeBitsKnown(uint32_t shape, uint32_t shape_have);

// The status of a shape of a window of `cap_bits` (the bits of
// WEB0_PL_WINCAP_*): OK, ERR_ARG for a bit the ABI does not name, or
// ERR_UNSUPPORTED for one the platform cannot make. `runtime` also needs the
// platform to change the shape of a window that is already there.
web0_pl_status_t ShapeBitsStatus(uint32_t cap_bits,
                                 uint32_t shape,
                                 uint32_t shape_have,
                                 bool runtime);

// The presets of `open` (1303): the bits a preset asks for, and the one
// switch of the presets that has no shape bit of its own. A `mode` the ABI
// does not name is ERR_ARG. The caller wrote its switches over the preset in
// `shape` and `shape_have`.
web0_pl_status_t ExpandWindowMode(int32_t mode,
                                  uint32_t* shape,
                                  uint32_t* shape_have,
                                  bool* skip_taskbar);

// The status of a shape of a window that wants to be out of the task bar:
// ERR_UNSUPPORTED where the platform has no task bar to stay out of (1304
// gives the platforms that can).
web0_pl_status_t SkipTaskbarStatus(uint32_t cap_bits, bool skip_taskbar);

// What a caller is, as `web0_pl_caller_kind_t` names it.
enum class CallerKind : int32_t {
  kHost = WEB0_PL_CALLER_HOST,
  kPage = WEB0_PL_CALLER_PAGE,
  kWorker = WEB0_PL_CALLER_WORKER,
};

// Who calls: the identity the host fills from the context of the call, never
// from the arguments of the plugin.
struct HostCaller {
  CallerKind kind = CallerKind::kHost;
  // A hint of the window the caller has in hand, checked again on the UI
  // thread; 0 where there is none.
  int64_t window_id = 0;
  // The id of the context of the process.
  uint64_t context = 0;
  // The words of the frame token, or of the worker token where there is one.
  uint64_t token_hi = 0;
  uint64_t token_lo = 0;
  std::string origin;
};

// A rectangle in screen points.
struct HostRect {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 0;
  int32_t height = 0;
};

// What a window is doing, as a snapshot of the UI thread.
struct HostWindowState {
  HostRect bounds;
  int32_t show = WEB0_PL_SHOW_NORMAL;
  int32_t on_top = 0;
  int32_t focused = 0;
};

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

// What a source may do with a window: the capability model of 1602, as the
// operations of the plugin calls and the window manager name it. The
// identity of a caller comes from the host, never from the arguments of the
// JS; the manager checks the capability before anything touches a window.
enum class WindowAction {
  kRead,
  kWrite,
  kShape,
  kCreate,
  kOthers,
};

// What one window operation asks the UI thread for.
enum class WindowOpKind {
  kCreate,
  kClose,
  kShow,
  kHide,
  kBoundsGet,
  kBoundsSet,
  kMove,
  kDrag,
  kIgnoreMouse,
  kShapeSet,
  // The operations of 1303.
  kTitleGet,
  kTitleSet,
  kFocus,
  kMinimize,
  kMaximize,
  kRestore,
  // One round trip that changes what it names.
  kSet,
};

// The edges of a rectangle a `kSet` names (1303): one bit per side, so the
// sides the call did not write keep what the window has.
inline constexpr uint32_t kEdgeX = 1u << 0;
inline constexpr uint32_t kEdgeY = 1u << 1;
inline constexpr uint32_t kEdgeWidth = 1u << 2;
inline constexpr uint32_t kEdgeHeight = 1u << 3;
inline constexpr uint32_t kEdgeAll = kEdgeX | kEdgeY | kEdgeWidth | kEdgeHeight;

// The capability an operation asks for (1602, 1303).
WindowAction WindowActionOf(WindowOpKind kind);
// Whether the operation names a shape next to its own capability: a `kSet`
// with shape bits wants `win:shape` next to `win:write`, and a caller that
// lacks either has the whole call refused (1303).
struct WindowOp;
bool WindowOpWantsShape(const WindowOp& op);

// The ask of the close of a window that a subscriber may prevent (1303). The
// UI thread asks; the answer comes on the UI thread too, once every close
// subscriber ran its callback, or two seconds had passed, whichever was
// first: `allowed` is false where one of them prevented the close, and true
// where nobody did, or where the window has no close subscriber at all.
using CloseDecided = base::OnceCallback<void(bool allowed)>;

struct WindowOp {
  WindowOpKind kind = WindowOpKind::kClose;
  // The identity of the caller, as the service filled it.
  HostCaller caller;
  int64_t window_id = 0;
  // kBoundsSet, the position of kMove, and the bounds of kSet.
  HostRect bounds;
  // kShapeSet, and the shape of kSet: the bits, and the ones the caller
  // wrote.
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  // kIgnoreMouse: the mouse goes below, and its moves still come.
  bool ignore_mouse = false;
  bool forward_mouse = false;
  // kSet: the edges of `bounds` the ask names, and the title it names. An
  // empty mask leaves the bounds alone; `title_have` says the title was
  // written, empty string included (1303).
  uint32_t bounds_have = 0;
  bool title_have = false;
  std::string title;
  // kCreate (1303): what the options of the ask named. The shape bits carry
  // the switches; the preset rides in `mode`, expanded by the UI thread.
  std::string url;
  int32_t trust = WEB0_PL_TRUST_APP;
  int32_t nav = WEB0_PL_NAV_EXTERNAL;
  uint32_t cap = 0;
  int32_t mode = WEB0_PL_MODE_NORMAL;
  HostRect limit;  // min_width/height in xy, max_width/height in width/height
  HostRect origin; // x and y of the content, where the ask wrote them
  bool center = true;
  bool origin_have = false;
  std::string window_title;
  uint32_t background = 0;
  bool background_have = false;
  bool skip_taskbar = false;
  bool show = true;
  int64_t parent = 0;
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

// The callback of a subscription, with the data the host drops once.
struct HostEventCallback {
  void* data = nullptr;
  web0_pl_event_cb_t call = nullptr;
  web0_pl_drop_t drop = nullptr;
};

// The V8 side of a context: it delivers one event on the runner of the
// context. `dispatch` is the PluginContext, which the service never reads.
using EventDeliverFn = void (*)(void* dispatch,
                                const HostEventCallback& cb,
                                const HostEvent& event);

// The most bytes one message of the host channel carries (1303): the page
// refuses a larger ask before it leaves the renderer, and the service
// refuses one the startup script made.
inline constexpr size_t kHostMessageByteMax = 1024 * 1024;
// The most messages of the host channel that wait at once (1303): a channel
// that is full drops the newest ask, never an older one.
inline constexpr size_t kHostMessageInFlightMax = 1024;

// The most mergeable event deliveries one runtime may have queued at once
// (1605), across windows and channels. A slot the cap dropped still holds a
// task that runs and delivers nothing, so it does not count here. A mergeable
// event that finds the runtime at the cap drops the oldest mergeable event of
// it; a sequential event never drops.
inline constexpr size_t kEventDeliverMax = 4096;

// One message between a page and the startup script (1303): who sent it, and
// what it says. The bytes are a value the sender serialized with the
// structured clone of V8; the receiver deserializes them on its own thread.
struct HostMessage {
  // The window the sender speaks for, 0 where it has none (a worker of an
  // origin whose window went away).
  int64_t window_id = 0;
  uint32_t generation = 0;
  std::string channel;
  std::vector<uint8_t> bytes;
};

// The V8 side of the context of the startup script: it delivers one message
// of the host channel on the runner of the context. `dispatch` is the
// receiver's own state, which the service never reads.
using HostMessageDeliverFn = void (*)(void* dispatch,
                                      const HostMessage& message);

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
  // the main frame runs the `__web0Msg` the client installed there (1303). A
  // window that is gone, and a frame that has not committed, drop it.
  virtual void SendMessage(int64_t window_id,
                           const std::string& channel,
                           const std::vector<uint8_t>& bytes) = 0;

 protected:
  HostUi() = default;
};

// What the service knows of a context, from its registration.
struct HostContext {
  CallerKind kind = CallerKind::kHost;
  std::string origin;
  uint64_t token_hi = 0;
  uint64_t token_lo = 0;
  // The sequence of the context: where events and the drops they carry run.
  scoped_refptr<base::SequencedTaskRunner> runner;
  // The V8 side of the context, for `deliver`.
  void* dispatch = nullptr;
  EventDeliverFn deliver = nullptr;
  // The receiver of the messages of the host channel (1303): the startup
  // script sets it, a page or a worker leaves it empty.
  HostMessageDeliverFn msg_deliver = nullptr;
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
  uint64_t RegisterContext(HostContext info);
  // Cancels every call and drops every subscription of the context, then
  // forgets it. Called on the thread of the context, before its state goes.
  void UnregisterContext(uint64_t id);
  // The identity of a context, as `caller_get` answers it. False where the id
  // names no live context.
  bool CallerOf(uint64_t id, HostCaller* out) const;

  // One window operation: the slot is allocated, the UI task posted, and the
  // token answered. `call` may be null for the zero waker.
  web0_pl_status_t StartOp(uint64_t context,
                           WindowOp op,
                           const web0_pl_call_t* call,
                           uint64_t* out_token);
  // The result of `token`: WEB0_PL_PENDING keeps the slot, WEB0_PL_OK takes
  // it with `out`, and WEB0_PL_ERR_CLOSED is a slot that was cancelled.
  web0_pl_status_t TakeCall(uint64_t context, uint64_t token, HostResult* out);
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
  bool PostHostMessage(uint64_t context, std::string channel,
                       std::vector<uint8_t> bytes);
  // One message of the host channel, from the startup script to the page of
  // `window_id` (1303). Only the context of the startup script may send;
  // false where the ask was refused, the client could not take it, or the
  // messages on their way already fill the channel.
  bool SendToPage(uint64_t context,
                  int64_t window_id,
                  std::string channel,
                  std::vector<uint8_t> bytes);
  // The messages of the host channel that wait, for the tests.
  size_t MessageCount() const;

  // One id of the process, from the same space the calls and the
  // subscriptions draw theirs from. The ids of a message subscription of a
  // page share it, so one `off` answers a window subscription and a message
  // subscription alike (1303).
  static uint64_t AllocId();

  // The one service of the process. Public only so that the holder of the
  // singleton may make it.
  HostService();
  ~HostService();

 private:
  // The mergeable channels of the events (1605): the kinds of one channel
  // replace each other while one task is in flight, so a callback hears the
  // latest state and no stale one. `focused` and `blurred` are one channel,
  // `shown` and `hidden` another; the sequential kinds have no channel.
  static constexpr int kEventChannelCount = 5;

  // The task of `ui_post`, shared with the UI thread: the arbitration of who
  // frees the block is one compare-and-swap of `state`.
  struct UiCall {
    enum State : int { kQueued = 0, kRunning, kDone, kCancelled };
    std::atomic<int> state{kQueued};
    void* data = nullptr;
    web0_pl_ui_run_t run = nullptr;
    web0_pl_drop_t drop = nullptr;
  };

  // One slot of a call the UI thread fills.
  struct Call {
    enum State : int { kPending = 0, kDone, kCancelled };
    uint64_t context = 0;
    std::atomic<int> state{kPending};
    HostResult result;
    web0_pl_waker_t waker = {};
    // The block of a `ui_post`, where the call is one.
    std::shared_ptr<UiCall> ui;
  };

  // One subscription to the events of a window. The latest event of each
  // channel waits here while one task of that channel is in flight; the
  // sequential kinds go one task each, in order (1605).
  struct Subscription {
    uint64_t id = 0;
    uint64_t context = 0;
    int64_t window_id = 0;
    uint32_t kind_mask = 0;
    HostEventCallback cb;
    bool active = false;
    // The window closed: `closed` went out, and no other event follows.
    bool closing = false;
    // The data of the subscription went, once.
    bool dropped = false;
    std::array<HostEvent, kEventChannelCount> latest{};
    std::array<bool, kEventChannelCount> latest_have{};
    std::array<bool, kEventChannelCount> posted{};
    // The order of the task of each channel, and the flag the cap of the
    // runtime sets: a task of a dropped slot delivers nothing, and its run
    // only counts the slot out.
    std::array<uint64_t, kEventChannelCount> posted_seq{};
    std::array<bool, kEventChannelCount> cap_dropped{};
  };

  // One context, with the flag a task that outlives it reads.
  struct Context {
    uint64_t id = 0;
    HostContext info;
    std::shared_ptr<std::atomic<bool>> alive;
    // The event tasks of the context that did not run yet (1605): the
    // mergeable ones and the sequential ones together, the tombstones of the
    // cap included.
    size_t in_flight = 0;
    // Of those, the slots the cap marked dropped: their task runs and
    // delivers nothing, so the cap sees in_flight - dropped deliveries.
    size_t dropped = 0;
  };

  // One ask of a close the subscribers may prevent (1303). The ask lives
  // until it was decided; `prevented` is the flag the functions of the
  // subscribers set, and `pending` counts the subscribers whose callback has
  // not run yet.
  struct CloseRequest {
    int64_t window_id = 0;
    uint32_t generation = 0;
    // The state of the window when the ask was made.
    HostWindowState state;
    // The flag a prevent() of a subscriber set, and the subscribers whose
    // callback has not run yet. Both under `lock_`.
    bool prevented = false;
    size_t pending = 0;
    bool decided = false;
    CloseDecided done;
  };

  // One message of the host channel that waits (1303). The entry owns its
  // bytes from the sender to the receiver, on no thread in between: it is
  // erased on the thread that closes the sender or the receiver, and moved
  // out on the runner of the receiver. The window the sender speaks for is
  // 0 until the UI thread resolved it.
  struct PendingHostMessage {
    uint64_t sender = 0;
    uint64_t target = 0;
    HostCaller caller;
    int64_t window_id = 0;
    uint32_t generation = 0;
    std::string channel;
    std::vector<uint8_t> bytes;
  };

  // Completes the slot `token` with `result`, from the UI thread: the waker of
  // the plugin fires, or a zero waker frees the slot at once.
  static void Complete(uint64_t token, HostResult result);
  // Posts `task` to the UI thread through `ui`, with `lock_` held: the
  // entry of the call and the post are one critical section, so a shutdown
  // that runs between them cannot cancel, drop and then have the post go out.
  // The post never runs the task on the calling thread.
  bool PostToUiLocked(HostUi* ui, base::OnceClosure task);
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
  // runner, and counts the task out of the runtime (1605).
  static void DeliverEvent(uint64_t context,
                           uint64_t subscription,
                           int channel);
  // Delivers one sequential event on the runner of its subscription: the
  // events of a sequential kind never merge and never drop (1605).
  static void DeliverSequential(uint64_t context,
                                uint64_t subscription,
                                HostEvent event);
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
  // The registration of the context `id`, with `lock_` held, and the identity
  // of the caller filled from it: null with `status` saying why where the
  // service cannot take a call of it. `caller` may be null where the entry
  // names no identity.
  const HostContext* BeginLocked(uint64_t id,
                                 HostCaller* caller,
                                 web0_pl_status_t* status);
  // Posts `task` for the slot `token` with `lock_` held: the entry and the
  // post are one critical section, and a refused post erases the slot.
  bool PostCallLocked(uint64_t token, base::OnceClosure task);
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
  // Delivers one message on the runner of the startup script (1303).
  static void DeliverHostMessage(uint64_t message);
  // Runs one SendMessage of the UI side, where the hub is there (1303).
  static void RunSendOnUi(int64_t window_id,
                          std::string channel,
                          std::vector<uint8_t> bytes);
  std::shared_ptr<const Context> FindContext(uint64_t id) const;
  mutable base::Lock lock_;
  HostUi* ui_ = nullptr;
  uint32_t cap_ = 0;
  std::map<uint64_t, std::shared_ptr<Context>> context_li_;
  std::map<uint64_t, Call> call_li_;
  std::map<uint64_t, Subscription> subscription_li_;
  // The asks of a close that wait for their subscribers (1303).
  std::map<uint64_t, CloseRequest> close_li_;
  // The messages of the host channel that wait: from a sender that is
  // resolving its window on the UI thread, and from one whose delivery is on
  // its way to the runner of the startup script (1303).
  std::map<uint64_t, PendingHostMessage> msg_li_;
  // The messages of the startup script that wait for the UI thread (1303):
  // their number is the one the cap of the channel keeps.
  size_t send_in_flight_ = 0;
  // The last line about a cap with nothing mergeable to drop, so a page that
  // posts only sequential events does not flood the log.
  base::TimeTicks last_spill_log_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_HOST_SERVICE_H_
