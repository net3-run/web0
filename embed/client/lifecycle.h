#ifndef WEB0_CLIENT_LIFECYCLE_H_
#define WEB0_CLIENT_LIFECYCLE_H_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"

// The application lifecycle of the startup script (1604): what keeps the app
// alive without a window, what a pending ask of the script may answer, and
// the events that go from the browser to the script.
//
// Nothing of //content and nothing of V8 is here. The keep-alive and the ask
// are plain types a unit test runs as they are; the events are a process-wide
// hub that carries function pointers and task runners only, so the browser
// side (browser_main_parts.cc, window.cc) and the script side (runtime.cc)
// meet without knowing each other.

namespace web0 {

// A source that keeps the application alive while no window is left (1604).
// A source is counted once however often it is added; the app quits when the
// windows are gone and the set is empty.
enum class KeepAliveSource : uint32_t {
  // The startup script called `keepAlive(true)` of `web0:app`.
  kScript = 1u << 0,
  // A tray icon is on the system tray. The tray plugin of a later card adds
  // and removes this one through its ABI.
  kTray = 1u << 1,
};

// The keep-alive sources of the application. The UI thread reads and writes
// it; the sources are its own decisions.
class KeepAlive {
 public:
  // Marks `source` present. Adding what is there already is nothing.
  void Add(KeepAliveSource source);
  // Marks `source` gone. Releasing what is not there is nothing.
  void Release(KeepAliveSource source);
  // Whether anything keeps the application alive.
  bool Any() const { return bits_ != 0; }

 private:
  uint32_t bits_ = 0;
};

// The keep-alive of the process, on the UI thread. The tray plugin of a later
// card reaches it from its ABI entry; the startup script does through
// `keepAlive` of `web0:app` (1604).
KeepAlive& ProcessKeepAlive();

// One ask the startup script may answer: the `before_quit` of an exit, or the
// `new_window` of a page (1604). The first verdict wins, whatever came later
// answers nothing.
class PendingAsk {
 public:
  // kPending: nobody answered. kOpen: the script said yes (`before_quit` may
  // not say yes by its own call: there a missing answer is a yes). kBlocked:
  // the script said no. kTimedOut: the deadline came first.
  enum class State { kPending, kOpen, kBlocked, kTimedOut };

  State state() const { return state_; }

  // The script answered: `open` for a yes, `!open` for a prevent or a
  // refusal. True where this call was the first verdict; false for an answer
  // that came late or twice, which changes nothing.
  bool Answer(bool open);
  // The deadline came first. True where the ask was pending, and the state is
  // kTimedOut from here on; false where a verdict was already in.
  bool Timeout();

 private:
  State state_ = State::kPending;
};

// The kinds of the app events of the startup script (1604). The vocabulary is
// closed: an `on` with a name outside it throws.
enum class AppEventKind : uint32_t {
  kBeforeQuit = 0,      // an exit began; the script may block it for a while
  kWindowAllClosed = 1, // the last window is gone
  kNewWindow = 2,       // a page asked for a window; the script may open one
  kUnresponsive = 3,    // the page of a window stopped answering
  kError = 4,           // an uncaught error of the startup script itself
};

inline constexpr uint32_t kAppEventCount = 5;
inline constexpr uint32_t kAppEventAll = (1u << kAppEventCount) - 1;

inline constexpr uint32_t AppEventBit(AppEventKind kind) {
  return 1u << static_cast<uint32_t>(kind);
}

// The kind `name` names, where the vocabulary of `on` has it.
std::optional<AppEventKind> AppEventOfName(std::string_view name);

// The name of `kind`, for a message about it.
std::string_view AppEventName(AppEventKind kind);

// What one app event carries. The fields a kind does not name stay at their
// zero.
struct AppEventPayload {
  AppEventKind kind = AppEventKind::kBeforeQuit;
  // The ask this event belongs to: the word the `prevent()` of a before_quit
  // or the `answer()` of a new_window names. 0 where the event has no ask.
  uint64_t request = 0;
  // The window of the event: the opener of a new_window ask, or the stuck
  // page of an unresponsive. 0 where there is none.
  int64_t window_id = 0;
  uint32_t generation = 1;
  // The url a new_window ask carries, or the message of an error.
  std::string text;
  // The name the page gave a new_window ask, or the stack of an error.
  std::string name;
  // A new_window ask: whether the page opened with a gesture, and the size
  // the features of the ask named.
  bool user_gesture = false;
  int32_t width = 0;
  int32_t height = 0;
  bool has_width = false;
  bool has_height = false;
};

// One subscription of the startup script. The data is the runtime's own, and
// the drop runs on the thread of the runtime, where the functions it holds
// live.
struct AppEventCallback {
  void* data = nullptr;
  // There for the shape of a callback; the deliverer of the sink does the
  // work of a delivery, as the events of a window do (1303).
  void (*call)(void* data, const AppEventPayload& payload) = nullptr;
  void (*drop)(void* data) = nullptr;
};

// The side of the startup script that hears the app events: its thread, and
// the deliverer that enters the isolate for every callback. The runtime sets
// it when it comes up and clears it when it stops.
struct AppEventSink {
  // The thread of the startup script, where every callback runs.
  scoped_refptr<base::SequencedTaskRunner> runner;
  // False once the runtime stopped: a delivery that arrives then answers
  // nothing.
  std::shared_ptr<std::atomic<bool>> alive;
  void* dispatch = nullptr;
  // Enters the isolate of the runtime and calls one callback of the
  // subscription, with the scopes of the runtime up.
  using DeliverFn = void (*)(void* dispatch,
                             const AppEventCallback& cb,
                             const AppEventPayload& payload);
  DeliverFn deliver = nullptr;
};

// The app events and the pending asks of the process. The browser side asks
// who would hear an event and delivers it; the runtime subscribes, answers
// the asks and holds the only sink. One lock guards the tables, as the
// window events of 1302 have theirs.
//
// Two id spaces keep `off` unambiguous: this hub gives every subscription and
// every ask an id at or above kAppIdBase, and HostService gives its calls, its
// subscriptions and its message subscriptions ids below it. A word of the one
// space never names a live entry of the other, so `app.off(id)` of
// `web0:app` is a no-op on a window subscription and `off` of `web0:window` is
// a no-op on an app subscription.
inline constexpr uint64_t kAppIdBase = uint64_t{1} << 52;

class AppEvents {
 public:
  static AppEvents& Get();
  AppEvents();
  ~AppEvents();
  AppEvents(const AppEvents&) = delete;
  AppEvents& operator=(const AppEvents&) = delete;

  // The sink of the startup script, from its thread. One sink at a time.
  void SetSink(AppEventSink sink);
  // Lets the sink and every subscription go, dropping their callback data.
  // From the thread of the runtime, before its isolate is gone.
  void ClearSink();

  // Subscribes to the kinds of `kind_mask`, from the thread of the runtime.
  // The id of the subscription, or 0 where no sink is up.
  uint64_t Subscribe(uint32_t kind_mask, const AppEventCallback& cb);
  // Ends the subscription, dropping its callback data at once. From the
  // thread of the runtime; the delivery tasks of the subscription name it by
  // id, so one that is already queued finds nothing.
  void Unsubscribe(uint64_t subscription);

  // Whether anyone would hear `kind`, from any thread.
  bool HasSubscriber(AppEventKind kind) const;

  // Delivers `payload` to every subscriber of its kind, on the thread of the
  // runtime. False where nobody would hear it. `done`, where it is there,
  // runs once every callback of this delivery finished; it is a closure that
  // posts itself home, so it may run from any thread.
  bool Deliver(const AppEventPayload& payload, base::OnceClosure done = {});

  // One ask the script may answer, with an id of the process that never
  // comes again.
  uint64_t OpenAsk();
  // The answer of the script for the ask: true where it was the first
  // verdict. Any thread; the answer() and prevent() of the script call it.
  bool AnswerAsk(uint64_t request, bool open);
  // The deadline came first. True where the ask was pending. From the thread
  // that keeps the deadline, the UI thread.
  bool TimeoutAsk(uint64_t request);
  // The state of the ask, where it is still held.
  std::optional<PendingAsk::State> AskState(uint64_t request) const;
  // Forgets the ask, once its verdict was read.
  void CloseAsk(uint64_t request);

  // Forgets the sink, the subscriptions and the asks. Only for a test, or a
  // place where nothing is being delivered: it drops the callback data where
  // it is called, as ClearSink does on the thread of the runtime.
  void Reset();

  // The one hub of the process. Public only so that the holder of the
  // singleton may make it, as the window service does.

 private:
  struct Subscription {
    uint32_t kind_mask = 0;
    AppEventCallback cb;
    // The data of the callback went, once; the erase and the drop are one
    // step from the thread of the runtime, so a subscription is dropped
    // exactly once.
    bool dropped = false;
  };

  // One delivery, on the thread of the runtime: the subscription is looked
  // up here, so one that was ended already answers nothing, and the count of
  // the delivery moves once the callback returned.
  static void DeliverTask(uint64_t subscription,
                          AppEventPayload payload,
                          std::shared_ptr<base::OnceClosure> done,
                          std::shared_ptr<int> left);

  mutable base::Lock lock_;
  AppEventSink sink_;
  std::map<uint64_t, Subscription> subscription_li_;
  std::map<uint64_t, PendingAsk> ask_li_;
  // One counter of the id space that starts at kAppIdBase: a word a script
  // holds names one thing of this hub for as long as the process lives, and
  // no word of HostService.
  uint64_t next_id_ = kAppIdBase;
};

}  // namespace web0

#endif  // WEB0_CLIENT_LIFECYCLE_H_
