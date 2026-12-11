#ifndef WEB0_PLUGIN_HOST_SERVICE_H_
#define WEB0_PLUGIN_HOST_SERVICE_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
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
    WEB0_PL_SHAPE_FORWARD_MOUSE;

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
};

struct WindowOp {
  WindowOpKind kind = WindowOpKind::kClose;
  // The identity of the caller, as the service filled it.
  HostCaller caller;
  int64_t window_id = 0;
  // kBoundsSet, and the position of kMove.
  HostRect bounds;
  // kShapeSet: the bits, and the ones the caller wrote.
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  // kIgnoreMouse: the mouse goes below, and its moves still come.
  bool ignore_mouse = false;
  bool forward_mouse = false;
  // kCreate.
  std::string url;
  int32_t trust = WEB0_PL_TRUST_APP;
  int32_t nav = WEB0_PL_NAV_EXTERNAL;
  uint32_t cap = 0;
};

// One event of a window, as the UI thread made it.
struct HostEvent {
  int32_t kind = WEB0_PL_EVENT_MOVED;
  int64_t window_id = 0;
  uint32_t generation = 1;
  HostWindowState state;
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

// The UI thread side of the service: the windows, and the policy that says
// who may do what. Every method runs on the UI thread.
class HostUi {
 public:
  HostUi(const HostUi&) = delete;
  HostUi& operator=(const HostUi&) = delete;
  virtual ~HostUi() = default;

  // Posts `task` to the browser UI thread. False where the client is gone.
  virtual bool PostToUi(base::OnceClosure task) = 0;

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
  // subscriptions of the window, at most one task of a kind in flight, and the
  // closed one removes them after it went out.
  void WindowEvent(int64_t window_id,
                   uint32_t generation,
                   int32_t kind,
                   const HostWindowState& state);
  void WindowClosed(int64_t window_id, uint32_t generation);

  // The calls of the process that are pending, for the tests.
  size_t CallCount() const;

  // The one service of the process. Public only so that the holder of the
  // singleton may make it.
  HostService();
  ~HostService();

 private:
  // The events of this ABI: moved, resized, focused, blurred, closed, shown
  // and hidden.
  static constexpr int kEventKindCount = 7;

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

  // One subscription to the events of a window. The latest event of each kind
  // waits here while one task of that kind is in flight.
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
    std::array<HostEvent, kEventKindCount> latest{};
    std::array<bool, kEventKindCount> latest_have{};
    std::array<bool, kEventKindCount> posted{};
  };

  // One context, with the flag a task that outlives it reads.
  struct Context {
    uint64_t id = 0;
    HostContext info;
    std::shared_ptr<std::atomic<bool>> alive;
  };

  // Completes the slot `token` with `result`, from the UI thread: the waker of
  // the plugin fires, or a zero waker frees the slot at once.
  static void Complete(uint64_t token, HostResult result);
  // Posts `task` to the UI thread through `ui`, with `lock_` held: the
  // entry of the call and the post are one critical section, so a shutdown
  // that runs between them cannot cancel, drop and then have the post go out.
  // The post never runs the task on the calling thread.
  bool PostToUiLocked(HostUi* ui, base::OnceClosure task);
  // The check of a new subscription, on the UI thread.
  static void CheckSubscription(uint64_t subscription,
                                HostUi* ui,
                                HostCaller caller,
                                int64_t window_id);
  // The verdict of the UI thread: activates the subscription, or removes it
  // and drops its data on the thread of its context.
  void SubscriptionChecked(uint64_t subscription, bool allowed);
  // Delivers the event of `kind` the subscription has waiting, on its runner.
  static void DeliverEvent(uint64_t subscription, int32_t kind);
  // Delivers `closed` and lets the subscription go, on its runner.
  static void CloseSubscription(uint64_t subscription);

  // Adds a slot of a call and answers its token, with `lock_` held.
  uint64_t AddCallLocked(uint64_t context, const web0_pl_waker_t& waker);
  // The UI host of the moment, for a task that runs on the UI thread.
  HostUi* CurrentUi() const;
  // The tasks of the UI thread: one operation of a window, and one closure of
  // the plugin.
  static void RunOpOnUi(uint64_t token, WindowOp op);
  static void RunUiTask(uint64_t token, std::shared_ptr<UiCall> ui);
  std::shared_ptr<const Context> FindContext(uint64_t id) const;
  mutable base::Lock lock_;
  HostUi* ui_ = nullptr;
  uint32_t cap_ = 0;
  std::map<uint64_t, std::shared_ptr<Context>> context_li_;
  std::map<uint64_t, Call> call_li_;
  std::map<uint64_t, Subscription> subscription_li_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_HOST_SERVICE_H_
