#include "web0/plugin/host_service.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"

namespace web0 {

namespace {

// The ids of the process, from 1: 0 is no id. The space stops below 2^52: the
// app events and the asks of the startup script hold that bit (kAppIdBase of
// lifecycle.h), so one `off` never names an entry of the other space. A token
// or a subscription names one call or one window.
constexpr uint64_t kIdMask = (uint64_t{1} << 52) - 1;

uint64_t NextId() {
  static std::atomic<uint64_t> next{0};
  uint64_t id = (next.fetch_add(1, std::memory_order_relaxed) & kIdMask);
  while (id == 0) {
    id = (next.fetch_add(1, std::memory_order_relaxed) & kIdMask);
  }
  return id;
}

// Whether a struct of the plugin is one this ABI reads: the same major
// version, and long enough for the fields the call names.
bool StructOkay(uint32_t abi_version, uint32_t struct_size, size_t need) {
  return WEB0_PL_ABI_MAJOR(abi_version) ==
             WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) &&
         struct_size >= need;
}

web0_pl_waker_t WakerOf(const web0_pl_call_t* call) {
  if (!call) {
    return web0_pl_waker_t{};
  }
  return call->waker;
}

// The kinds of the events of this ABI: moved, resized, focused, blurred,
// closed, shown, hidden, and the ready, close, title and unresponsive ones
// of 1303. The count follows the bits of the ABI, never a number of its own.
constexpr int kEventKindCount =
    std::bit_width(static_cast<uint32_t>(WEB0_PL_EVENT_ALL));

// The event of a window for a kind of the ABI, 0 where the kind is unknown.
uint32_t KindBit(int32_t kind) {
  return kind >= 0 && kind < kEventKindCount
             ? (1u << kind) & WEB0_PL_EVENT_ALL
             : 0;
}

// The mergeable channel of one kind of event (1605): the events of a channel
// replace each other while one task is in flight, so a callback hears the
// latest state and no stale one. -1 for a sequential kind: every event of one
// goes out in its own task, in order.
int ChannelOfKind(int32_t kind) {
  switch (kind) {
    case WEB0_PL_EVENT_MOVED:
      return 0;
    case WEB0_PL_EVENT_RESIZED:
      return 1;
    // Focus and blur are the one state of the keyboard: the latest wins.
    case WEB0_PL_EVENT_FOCUSED:
    case WEB0_PL_EVENT_BLURRED:
      return 2;
    // So are the shown and the hidden of a window.
    case WEB0_PL_EVENT_SHOWN:
    case WEB0_PL_EVENT_HIDDEN:
      return 3;
    case WEB0_PL_EVENT_TITLE:
      return 4;
    default:
      return -1;
  }
}

// The order of the event tasks the service posts (1605): the cap of a runtime
// drops the oldest mergeable event of its context by it.
uint64_t NextEventSeq() {
  static std::atomic<uint64_t> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

// Drops the data of a subscription, on the thread of its context.
void DropCallback(const HostEventCallback& cb) {
  if (cb.drop) {
    cb.drop(cb.data);
  }
}

}  // namespace

bool CallerStructOkay(const web0_pl_caller_t* caller) {
  return !caller ||
         StructOkay(caller->abi_version, caller->struct_size,
                    WEB0_PL_FIELD_END(web0_pl_caller_t, origin));
}

bool CallStructOkay(const web0_pl_call_t* call) {
  return !call ||
         StructOkay(call->abi_version, call->struct_size,
                    WEB0_PL_FIELD_END(web0_pl_call_t, waker));
}

bool ResultStructOkay(const web0_pl_result_t* result) {
  if (!result) {
    return false;
  }
  return result->struct_size >= WEB0_PL_FIELD_END(web0_pl_result_t, status) &&
         WEB0_PL_ABI_MAJOR(result->abi_version) ==
             WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION);
}

bool ShapeBitsKnown(uint32_t shape, uint32_t shape_have) {
  return ((shape | shape_have) & ~kShapeAll) == 0;
}

web0_pl_status_t ShapeBitsStatus(uint32_t cap_bits,
                                 uint32_t shape,
                                 uint32_t shape_have,
                                 bool runtime) {
  if (!ShapeBitsKnown(shape, shape_have)) {
    return WEB0_PL_ERR_ARG;
  }
  if (shape_have == 0) {
    return WEB0_PL_OK;
  }
  if (runtime && (cap_bits & WEB0_PL_WINCAP_LIVE_SHAPE) == 0) {
    return WEB0_PL_ERR_UNSUPPORTED;
  }
  // The capability of one bit: the decoration has two spellings, and the
  // mouse has the bits of the platform it changes.
  const auto supported = [cap_bits](uint32_t bit) {
    switch (bit) {
      case WEB0_PL_SHAPE_FRAMELESS:
      case WEB0_PL_SHAPE_DECORATED:
        return (cap_bits & WEB0_PL_WINCAP_FRAMELESS) != 0;
      case WEB0_PL_SHAPE_TRANSPARENT:
        return (cap_bits & WEB0_PL_WINCAP_TRANSPARENT) != 0;
      case WEB0_PL_SHAPE_ON_TOP:
        return (cap_bits & WEB0_PL_WINCAP_ON_TOP) != 0;
      case WEB0_PL_SHAPE_ACCEPT_EVENTS:
        return (cap_bits & WEB0_PL_WINCAP_IGNORE_MOUSE) != 0;
      case WEB0_PL_SHAPE_FORWARD_MOUSE:
        return (cap_bits & WEB0_PL_WINCAP_FORWARD_MOUSE) != 0;
      case WEB0_PL_SHAPE_RESIZABLE:
      case WEB0_PL_SHAPE_FULLSCREEN:
      case WEB0_PL_SHAPE_FOCUSABLE:
        return true;
      default:
        return false;
    }
  };
  for (uint32_t bit = 1; bit <= WEB0_PL_SHAPE_FOCUSABLE; bit <<= 1) {
    if ((shape_have & bit) != 0 && !supported(bit)) {
      return WEB0_PL_ERR_UNSUPPORTED;
    }
  }
  return WEB0_PL_OK;
}

web0_pl_status_t ExpandWindowMode(int32_t mode,
                                  uint32_t* shape,
                                  uint32_t* shape_have,
                                  bool* skip_taskbar) {
  *shape = 0;
  *shape_have = 0;
  *skip_taskbar = false;
  switch (mode) {
    case WEB0_PL_MODE_NORMAL:
      return WEB0_PL_OK;
    case WEB0_PL_MODE_FRAMELESS:
      *shape = WEB0_PL_SHAPE_FRAMELESS;
      *shape_have = WEB0_PL_SHAPE_FRAMELESS;
      return WEB0_PL_OK;
    case WEB0_PL_MODE_TRANSPARENT:
      *shape = WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT;
      *shape_have = *shape;
      return WEB0_PL_OK;
    case WEB0_PL_MODE_TOOL:
    case WEB0_PL_MODE_PET:
      *shape = WEB0_PL_SHAPE_FRAMELESS |
               (mode == WEB0_PL_MODE_PET ? WEB0_PL_SHAPE_TRANSPARENT : 0) |
               WEB0_PL_SHAPE_ON_TOP;
      *shape_have = *shape;
      // The presets of the tools and the pets are out of the task bar, which
      // is a capability of the platform of its own (1304 gives the ones that
      // have it).
      *skip_taskbar = true;
      return WEB0_PL_OK;
    case WEB0_PL_MODE_FULLSCREEN:
      *shape = WEB0_PL_SHAPE_FULLSCREEN;
      *shape_have = WEB0_PL_SHAPE_FULLSCREEN;
      return WEB0_PL_OK;
    default:
      return WEB0_PL_ERR_ARG;
  }
}

web0_pl_status_t SkipTaskbarStatus(uint32_t cap_bits, bool skip_taskbar) {
  if (!skip_taskbar || (cap_bits & WEB0_PL_WINCAP_SKIP_TASKBAR) != 0) {
    return WEB0_PL_OK;
  }
  return WEB0_PL_ERR_UNSUPPORTED;
}

// The capability an operation asks for (1602, 1303).
WindowAction WindowActionOf(WindowOpKind kind) {
  switch (kind) {
    case WindowOpKind::kCreate:
      return WindowAction::kCreate;
    case WindowOpKind::kBoundsGet:
    case WindowOpKind::kTitleGet:
      return WindowAction::kRead;
    case WindowOpKind::kIgnoreMouse:
    case WindowOpKind::kShapeSet:
      return WindowAction::kShape;
    case WindowOpKind::kClose:
    case WindowOpKind::kShow:
    case WindowOpKind::kHide:
    case WindowOpKind::kBoundsSet:
    case WindowOpKind::kMove:
    case WindowOpKind::kDrag:
    case WindowOpKind::kTitleSet:
    case WindowOpKind::kFocus:
    case WindowOpKind::kMinimize:
    case WindowOpKind::kMaximize:
    case WindowOpKind::kRestore:
    case WindowOpKind::kSet:
      return WindowAction::kWrite;
  }
  return WindowAction::kWrite;
}

bool WindowOpWantsShape(const WindowOp& op) {
  return op.kind == WindowOpKind::kSet && op.shape_have != 0;
}

// static
HostService& HostService::Get() {
  static base::NoDestructor<HostService> service;
  return *service;
}

HostService::HostService() = default;

HostService::~HostService() = default;

// static
void HostService::CancelUiCall(const std::shared_ptr<UiCall>& ui) {
  int expected = UiCall::kQueued;
  if (ui->state.compare_exchange_strong(expected, UiCall::kCancelled)) {
    DropCancelledUiCall(ui);
  }
}

// static
void HostService::DropCancelledUiCall(const std::shared_ptr<UiCall>& ui) {
  if (ui->drop) {
    ui->drop(ui->data);
  }
  ui->data = nullptr;
  ui->drop = nullptr;
}

// static
void HostService::DropOnRunner(scoped_refptr<base::SequencedTaskRunner> runner,
                               const HostEventCallback& cb) {
  if (runner) {
    runner->PostTask(FROM_HERE, base::BindOnce(&DropCallback, cb));
  } else {
    DropCallback(cb);
  }
}

void HostService::SetUi(HostUi* ui) {
  struct UiCancel {
    scoped_refptr<base::SequencedTaskRunner> runner;
    std::shared_ptr<UiCall> ui;
  };
  std::vector<UiCancel> ui_cancel_li;
  std::vector<web0_pl_waker_t> wake_li;
  std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>,
                        HostEventCallback>>
      drop_li;
  std::vector<std::pair<uint64_t, CloseDecided>> decided;
  {
    base::AutoLock lock(lock_);
    ui_ = ui;
    if (ui) {
      return;
    }
    // The client is closing: nothing waits for a UI thread that is gone. A
    // call that waits hears ERR_STATE, once the wake runs outside the lock;
    // the blocks that never ran go back to their context, or free themselves
    // here where the context has no sequence any more.
    for (auto& [token, call] : call_li_) {
      if (call.ui) {
        // The task never runs now: the state goes to cancelled here, on the
        // UI thread, and only its data waits for the sequence of its context,
        // where the plugin keeps it.
        int ui_expected = UiCall::kQueued;
        if (call.ui->state.compare_exchange_strong(ui_expected,
                                                   UiCall::kCancelled)) {
          scoped_refptr<base::SequencedTaskRunner> runner;
          const auto context = context_li_.find(call.context);
          if (context != context_li_.end()) {
            runner = context->second->info.runner;
          }
          ui_cancel_li.push_back({std::move(runner), call.ui});
        }
      }
      int expected = Call::kPending;
      if (!call.state.compare_exchange_strong(expected, Call::kDone)) {
        continue;
      }
      HostResult result;
      result.status = WEB0_PL_ERR_STATE;
      call.result = std::move(result);
      if (call.waker.ctx != 0 && call.waker.wake) {
        wake_li.push_back(call.waker);
      }
    }
    // A slot nobody waits for goes at once; one with a waker stays for the
    // take that follows the wake.
    for (auto it = call_li_.begin(); it != call_li_.end();) {
      if (it->second.waker.ctx == 0 || !it->second.waker.wake) {
        it = call_li_.erase(it);
      } else {
        ++it;
      }
    }
    for (auto& [id, subscription] : subscription_li_) {
      if (subscription.dropped) {
        continue;
      }
      subscription.dropped = true;
      scoped_refptr<base::SequencedTaskRunner> runner;
      const auto context = context_li_.find(subscription.context);
      if (context != context_li_.end()) {
        runner = context->second->info.runner;
      }
      drop_li.emplace_back(std::move(runner), subscription.cb);
    }
    subscription_li_.clear();
    // The asks of a close wait for subscribers that are gone: the window
    // stays, which is the answer of a client on its way out.
    for (auto& [id, request] : close_li_) {
      if (request.decided) {
        continue;
      }
      request.decided = true;
      decided.emplace_back(id, std::move(request.done));
    }
    close_li_.clear();
    // The messages that wait go with the client: a task that still names one
    // finds no entry (1303).
    msg_li_.clear();
  }
  for (const web0_pl_waker_t& waker : wake_li) {
    waker.wake(waker.ctx);
  }
  for (auto& [runner, cb] : drop_li) {
    DropOnRunner(std::move(runner), cb);
  }
  // SetUi(nullptr) runs on the UI thread: the answer of a close ask is at
  // home here.
  for (auto& [id, done] : decided) {
    std::move(done).Run(false);
  }
  for (UiCancel& cancel : ui_cancel_li) {
    if (cancel.runner) {
      cancel.runner->PostTask(
          FROM_HERE,
          base::BindOnce(&HostService::DropCancelledUiCall, cancel.ui));
    } else {
      DropCancelledUiCall(cancel.ui);
    }
  }
}

void HostService::PublishCapabilities(uint32_t bits) {
  base::AutoLock lock(lock_);
  cap_ = bits;
}

uint32_t HostService::Capabilities() const {
  base::AutoLock lock(lock_);
  return cap_;
}

uint64_t HostService::RegisterContext(HostContext info) {
  const uint64_t id = NextId();
  auto context = std::make_shared<Context>();
  context->id = id;
  context->info = std::move(info);
  context->alive = std::make_shared<std::atomic<bool>>(true);
  base::AutoLock lock(lock_);
  context_li_.emplace(id, std::move(context));
  return id;
}

void HostService::UnregisterContext(uint64_t id) {
  std::vector<HostEventCallback> drop_li;
  std::vector<std::shared_ptr<UiCall>> ui_li;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(id);
    if (at == context_li_.end()) {
      return;
    }
    at->second->alive->store(false, std::memory_order_release);
    for (auto it = call_li_.begin(); it != call_li_.end();) {
      if (it->second.context != id) {
        ++it;
        continue;
      }
      if (it->second.ui) {
        ui_li.push_back(it->second.ui);
      }
      it = call_li_.erase(it);
    }
    for (auto it = subscription_li_.begin(); it != subscription_li_.end();) {
      if (it->second.context != id) {
        ++it;
        continue;
      }
      if (!it->second.dropped) {
        it->second.dropped = true;
        drop_li.push_back(it->second.cb);
      }
      it = subscription_li_.erase(it);
    }
    // The messages this context sent, and the ones on their way to it: the
    // bytes go here, on the thread that is closing (1303). A task that still
    // names one finds no entry, and drops nothing.
    std::erase_if(msg_li_, [id](const auto& item) {
      return item.second.sender == id || item.second.target == id;
    });
    context_li_.erase(at);
  }
  // The data of the plugin goes back on the thread that is closing.
  for (const HostEventCallback& cb : drop_li) {
    DropCallback(cb);
  }
  for (const std::shared_ptr<UiCall>& ui_call : ui_li) {
    CancelUiCall(ui_call);
  }
}

std::shared_ptr<const HostService::Context> HostService::FindContext(
    uint64_t id) const {
  base::AutoLock lock(lock_);
  const auto at = context_li_.find(id);
  return at == context_li_.end() ? nullptr : at->second;
}

bool HostService::CallerOf(uint64_t id, HostCaller* out) const {
  if (!out) {
    return false;
  }
  const std::shared_ptr<const Context> context = FindContext(id);
  if (!context || !context->alive->load(std::memory_order_acquire)) {
    return false;
  }
  out->kind = context->info.kind;
  out->window_id = 0;
  out->context = id;
  out->token_hi = context->info.token_hi;
  out->token_lo = context->info.token_lo;
  out->origin = context->info.origin;
  return true;
}

HostUi* HostService::CurrentUi() const {
  base::AutoLock lock(lock_);
  return ui_;
}

bool HostService::PostToUiLocked(HostUi* ui, base::OnceClosure task) {
  // The caller holds `lock_`: the entry of a call and its post are one
  // critical section with `SetUi(nullptr)`. The UI side only posts, it never
  // runs the task under this call.
  if (!ui) {
    return false;
  }
  return ui->PostToUi(std::move(task));
}

uint64_t HostService::AddCallLocked(uint64_t context,
                                    const web0_pl_waker_t& waker) {
  // The caller holds `lock_`.
  if (!context_li_.contains(context)) {
    return 0;
  }
  const uint64_t token = NextId();
  // A call holds an atomic of its state, so it is built in place.
  Call& call = call_li_[token];
  call.context = context;
  call.waker = waker;
  return token;
}

web0_pl_status_t HostService::StartOp(uint64_t context,
                                      WindowOp op,
                                      const web0_pl_call_t* call,
                                      uint64_t* out_token) {
  if (!out_token) {
    return WEB0_PL_ERR_ARG;
  }
  if (!CallStructOkay(call)) {
    return WEB0_PL_ERR_ABI;
  }
  uint64_t token = 0;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() || !ui_) {
      return WEB0_PL_ERR_STATE;
    }
    const HostContext& info = at->second->info;
    if (!info.runner) {
      // No sequence wakes the plugin: a call that waits would wait for a wake
      // that never comes, so it is refused here (1302).
      return WEB0_PL_ERR_ARG;
    }
    // The identity comes from the registration: the caller struct of the
    // plugin is a shape, and its window id a hint for the host alone.
    op.caller.kind = info.kind;
    op.caller.context = context;
    op.caller.token_hi = info.token_hi;
    op.caller.token_lo = info.token_lo;
    op.caller.origin = info.origin;
    if (info.kind != CallerKind::kHost) {
      op.caller.window_id = 0;
    }
    token = AddCallLocked(context, WakerOf(call));
    if (token == 0) {
      return WEB0_PL_ERR_STATE;
    }
    // The entry and the post are one critical section: a shutdown that lands
    // between them cannot cancel the slot and then have the post go out.
    if (!PostToUiLocked(ui_,
                        base::BindOnce(&HostService::RunOpOnUi, token,
                                       std::move(op)))) {
      call_li_.erase(token);
      return WEB0_PL_ERR_STATE;
    }
  }
  *out_token = token;
  return WEB0_PL_OK;
}

web0_pl_status_t HostService::TakeCall(uint64_t context,
                                       uint64_t token,
                                       HostResult* out) {
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  base::AutoLock lock(lock_);
  const auto at = call_li_.find(token);
  if (at == call_li_.end()) {
    return WEB0_PL_ERR_CLOSED;
  }
  Call& call = at->second;
  if (call.context != context) {
    return WEB0_PL_ERR_ARG;
  }
  const int state = call.state.load(std::memory_order_acquire);
  if (state == Call::kPending) {
    return WEB0_PL_PENDING;
  }
  if (state == Call::kCancelled) {
    call_li_.erase(at);
    return WEB0_PL_ERR_CLOSED;
  }
  *out = std::move(call.result);
  call_li_.erase(at);
  return WEB0_PL_OK;
}

void HostService::CancelCall(uint64_t context, uint64_t token) {
  std::shared_ptr<UiCall> ui;
  {
    base::AutoLock lock(lock_);
    const auto at = call_li_.find(token);
    if (at == call_li_.end() || at->second.context != context) {
      return;
    }
    Call& call = at->second;
    int expected = Call::kPending;
    if (call.state.compare_exchange_strong(expected, Call::kCancelled)) {
      ui = call.ui;
    }
    call_li_.erase(at);
  }
  if (!ui) {
    return;
  }
  // The task never ran: its block goes on the thread of its context, once. A
  // task that is running keeps it, and frees it on the UI thread.
  CancelUiCall(ui);
}

web0_pl_status_t HostService::PostUiTask(uint64_t context,
                                         const web0_pl_ui_task_t& task,
                                         const web0_pl_call_t* call,
                                         uint64_t* out_token) {
  if (!out_token) {
    return WEB0_PL_ERR_ARG;
  }
  // The fields of a short struct are not there: the length decides before a
  // field past it is read.
  if (!StructOkay(task.abi_version, task.struct_size,
                  WEB0_PL_FIELD_END(web0_pl_ui_task_t, drop))) {
    return WEB0_PL_ERR_ABI;
  }
  if (!task.run || !task.drop) {
    return WEB0_PL_ERR_ARG;
  }
  auto ui = std::make_shared<UiCall>();
  ui->data = task.data;
  ui->run = task.run;
  ui->drop = task.drop;
  uint64_t token = 0;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() || !ui_) {
      return WEB0_PL_ERR_STATE;
    }
    if (!at->second->info.runner) {
      // Without the sequence of the context, the result of the task wakes no
      // future: the call is refused before it is made.
      return WEB0_PL_ERR_ARG;
    }
    token = AddCallLocked(context, WakerOf(call));
    if (token == 0) {
      return WEB0_PL_ERR_STATE;
    }
    call_li_[token].ui = ui;
    // The slot and its post are one critical section (1302). On a refusal the
    // entry is erased here, and the block stays with the plugin, which frees
    // it once.
    if (!PostToUiLocked(
            ui_, base::BindOnce(&HostService::RunUiTask, token, std::move(ui)))) {
      call_li_.erase(token);
      return WEB0_PL_ERR_STATE;
    }
  }
  *out_token = token;
  return WEB0_PL_OK;
}

// static
void HostService::Complete(uint64_t token, HostResult result) {
  HostService& service = Get();
  web0_pl_waker_t waker = {};
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.call_li_.find(token);
    if (at == service.call_li_.end()) {
      // Cancelled while the UI thread ran it: the result goes nowhere.
      return;
    }
    Call& call = at->second;
    int expected = Call::kPending;
    if (!call.state.compare_exchange_strong(expected, Call::kDone)) {
      return;
    }
    call.result = std::move(result);
    waker = call.waker;
    if (waker.ctx == 0 || !waker.wake) {
      // Fire and forget: no future waits for the slot.
      service.call_li_.erase(at);
      return;
    }
  }
  // The wake posts on the runner of the context: it runs outside the lock,
  // where a plugin that completes at once cannot deadlock the service.
  waker.wake(waker.ctx);
}

// static
void HostService::RunOpOnUi(uint64_t token, WindowOp op) {
  HostService& service = Get();
  HostUi* ui = service.CurrentUi();
  if (!ui) {
    HostResult result;
    result.status = WEB0_PL_ERR_STATE;
    Complete(token, std::move(result));
    return;
  }
  ui->RunWindowOp(op, base::BindOnce(&HostService::Complete, token));
}

// static
void HostService::RunUiTask(uint64_t token, std::shared_ptr<UiCall> ui) {
  int expected = UiCall::kQueued;
  if (!ui->state.compare_exchange_strong(expected, UiCall::kRunning)) {
    // Cancelled before it ran: its block went with the cancel.
    return;
  }
  const base::TimeTicks start = base::TimeTicks::Now();
  HostResult result;
  result.status = ui->run ? ui->run(ui->data) : WEB0_PL_ERR_ARG;
  const base::TimeDelta took = base::TimeTicks::Now() - start;
  if (took > base::Milliseconds(16)) {
    LOG(WARNING) << "web0: a UI task of a plugin took "
                 << took.InMilliseconds() << "ms";
  }
  // The task ran: its block goes here, exactly once.
  if (ui->drop) {
    ui->drop(ui->data);
  }
  ui->data = nullptr;
  ui->drop = nullptr;
  ui->state.store(UiCall::kDone, std::memory_order_release);
  Complete(token, std::move(result));
}

web0_pl_status_t HostService::Subscribe(uint64_t context,
                                        int64_t window_id,
                                        uint32_t kind_mask,
                                        const HostEventCallback& cb,
                                        uint64_t* out_subscription) {
  if (!out_subscription || !cb.call) {
    return WEB0_PL_ERR_ARG;
  }
  if (kind_mask == 0 || (kind_mask & ~WEB0_PL_EVENT_ALL) != 0) {
    return WEB0_PL_ERR_ARG;
  }
  const uint64_t subscription = NextId();
  HostCaller caller;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() || !ui_) {
      return WEB0_PL_ERR_STATE;
    }
    if (!at->second->info.runner) {
      return WEB0_PL_ERR_ARG;
    }
    caller.kind = at->second->info.kind;
    caller.context = context;
    caller.token_hi = at->second->info.token_hi;
    caller.token_lo = at->second->info.token_lo;
    caller.origin = at->second->info.origin;
    Subscription entry;
    entry.id = subscription;
    entry.context = context;
    entry.window_id = window_id;
    entry.kind_mask = kind_mask;
    entry.cb = cb;
    subscription_li_.emplace(subscription, std::move(entry));
    // The subscription and its check are one critical section: a shutdown
    // that lands between them cannot drop the data and then have the check go
    // out.
    if (!PostToUiLocked(
            ui_, base::BindOnce(&HostService::CheckSubscription, subscription,
                                std::move(caller), window_id))) {
      // The UI is gone: the subscription never was, and its data stays with
      // the plugin, which frees it.
      subscription_li_.erase(subscription);
      return WEB0_PL_ERR_STATE;
    }
  }
  *out_subscription = subscription;
  return WEB0_PL_OK;
}

// static
void HostService::CheckSubscription(uint64_t subscription,
                                    HostCaller caller,
                                    int64_t window_id) {
  // On the UI thread: the UI side of the moment answers, and a client that
  // went since the post refuses the subscription.
  HostUi* ui = Get().CurrentUi();
  const bool allowed = ui && ui->CheckWindow(caller, window_id);
  Get().SubscriptionChecked(subscription, allowed);
}

void HostService::SubscriptionChecked(uint64_t subscription, bool allowed) {
  HostEventCallback cb;
  scoped_refptr<base::SequencedTaskRunner> runner;
  bool drop = false;
  {
    base::AutoLock lock(lock_);
    const auto at = subscription_li_.find(subscription);
    if (at == subscription_li_.end()) {
      // Unsubscribed, or the context closed, while the check ran: the data
      // went with that.
      return;
    }
    if (allowed) {
      at->second.active = true;
      return;
    }
    cb = at->second.cb;
    at->second.dropped = true;
    const auto context = context_li_.find(at->second.context);
    if (context != context_li_.end()) {
      runner = context->second->info.runner;
    }
    subscription_li_.erase(at);
    drop = true;
  }
  if (!drop) {
    return;
  }
  // The refusal drops the data on the thread of the context, where a value of
  // the plugin lives.
  DropOnRunner(std::move(runner), cb);
}

void HostService::Unsubscribe(uint64_t context, uint64_t subscription) {
  HostEventCallback cb;
  scoped_refptr<base::SequencedTaskRunner> runner;
  {
    base::AutoLock lock(lock_);
    const auto at = subscription_li_.find(subscription);
    if (at == subscription_li_.end() || at->second.context != context) {
      return;
    }
    cb = at->second.cb;
    at->second.dropped = true;
    const auto context_at = context_li_.find(at->second.context);
    if (context_at != context_li_.end()) {
      runner = context_at->second->info.runner;
    }
    subscription_li_.erase(at);
  }
  // The drop goes on the runner of the context, after the callback that may
  // be running: a callback that stops its own subscription does not free its
  // data under itself.
  DropOnRunner(std::move(runner), cb);
}

size_t HostService::SubscriptionCount() const {
  base::AutoLock lock(lock_);
  return subscription_li_.size();
}

size_t HostService::CallCount() const {
  base::AutoLock lock(lock_);
  return call_li_.size();
}

// static
uint64_t HostService::AllocId() {
  return NextId();
}

bool HostService::PostHostMessage(uint64_t context,
                                  std::string channel,
                                  std::vector<uint8_t> bytes) {
  // A channel of absurd length is as much a burden as a body of one: the cap
  // of a message covers both.
  if (channel.size() > kHostMessageByteMax ||
      bytes.size() > kHostMessageByteMax) {
    LOG(WARNING) << "web0: a message of the host channel is over its cap";
    return false;
  }
  const uint64_t message = NextId();
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() ||
        !at->second->alive->load(std::memory_order_acquire)) {
      return false;
    }
    // The receiver is the one context of the startup script: it is the only
    // one that carries a deliverer for the channel (1303).
    const auto target = std::find_if(
        context_li_.begin(), context_li_.end(), [](const auto& item) {
          return item.second->info.kind == CallerKind::kHost &&
                 item.second->info.msg_deliver != nullptr &&
                 item.second->info.runner;
        });
    if (target == context_li_.end()) {
      LOG(WARNING) << "web0: a page message found no startup script";
      return false;
    }
    if (msg_li_.size() >= kHostMessageInFlightMax) {
      // The channel is full: the newest ask is the one that goes (1303).
      LOG(WARNING) << "web0: the host channel is full, a message was dropped";
      return false;
    }
    PendingHostMessage& entry = msg_li_[message];
    entry.sender = context;
    entry.target = target->first;
    entry.caller.kind = at->second->info.kind;
    entry.caller.context = context;
    entry.caller.token_hi = at->second->info.token_hi;
    entry.caller.token_lo = at->second->info.token_lo;
    entry.caller.origin = at->second->info.origin;
    entry.channel = std::move(channel);
    entry.bytes = std::move(bytes);
    // The entry and the post of the resolve are one critical section, as the
    // entry of a call and its post are (1302). The message waits here until
    // the resolve looked at it; the sender or the receiver closing takes it
    // out from under the task.
    if (!PostToUiLocked(ui_,
                        base::BindOnce(&HostService::RouteHostMessage,
                                       message))) {
      msg_li_.erase(message);
      return false;
    }
  }
  return true;
}

// static
void HostService::RouteHostMessage(uint64_t message) {
  // On the UI thread: the identity of the sender is a fact of this thread.
  HostService& service = Get();
  HostCaller caller;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.msg_li_.find(message);
    if (at == service.msg_li_.end()) {
      return;
    }
    caller = at->second.caller;
  }
  HostUi* ui = service.CurrentUi();
  if (!ui) {
    base::AutoLock lock(service.lock_);
    service.msg_li_.erase(message);
    return;
  }
  const HostSender sender = ui->SenderOf(caller);
  scoped_refptr<base::SequencedTaskRunner> runner;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.msg_li_.find(message);
    if (at == service.msg_li_.end()) {
      // The sender or the receiver closed while the resolve ran: the message
      // went with them.
      return;
    }
    if (sender.window_id == 0) {
      LOG(WARNING) << "web0: a page message has no window to name";
      service.msg_li_.erase(at);
      return;
    }
    at->second.window_id = sender.window_id;
    at->second.generation = sender.generation;
    const auto context = service.context_li_.find(at->second.target);
    if (context == service.context_li_.end() ||
        !context->second->alive->load(std::memory_order_acquire) ||
        !context->second->info.msg_deliver || !context->second->info.runner) {
      service.msg_li_.erase(at);
      return;
    }
    runner = context->second->info.runner;
  }
  if (!runner->PostTask(
          FROM_HERE,
          base::BindOnce(&HostService::DeliverHostMessage, message))) {
    // The receiver's sequence refused the task: no delivery waits for the
    // entry any more, so it goes here (1303).
    LOG(WARNING) << "web0: the sequence of the startup script refused a "
                    "message";
    base::AutoLock lock(service.lock_);
    service.msg_li_.erase(message);
  }
}

// static
void HostService::DeliverHostMessage(uint64_t message) {
  // On the runner of the startup script. The entry is taken out first: a
  // close that lands under the call finds no message to erase (1303).
  HostService& service = Get();
  HostMessage out;
  void* dispatch = nullptr;
  HostMessageDeliverFn deliver = nullptr;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.msg_li_.find(message);
    if (at == service.msg_li_.end()) {
      return;
    }
    const auto context = service.context_li_.find(at->second.target);
    if (context == service.context_li_.end() ||
        !context->second->alive->load(std::memory_order_acquire)) {
      service.msg_li_.erase(at);
      return;
    }
    out.window_id = at->second.window_id;
    out.generation = at->second.generation;
    out.channel = std::move(at->second.channel);
    out.bytes = std::move(at->second.bytes);
    dispatch = context->second->info.dispatch;
    deliver = context->second->info.msg_deliver;
    service.msg_li_.erase(at);
  }
  if (deliver) {
    // The receiver checks its own life, as the deliverer of an event does.
    deliver(dispatch, out);
  }
}

bool HostService::SendToPage(uint64_t context,
                             int64_t window_id,
                             std::string channel,
                             std::vector<uint8_t> bytes) {
  if (channel.size() > kHostMessageByteMax ||
      bytes.size() > kHostMessageByteMax) {
    LOG(WARNING) << "web0: a message of the startup script is over its cap";
    return false;
  }
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() ||
        !at->second->alive->load(std::memory_order_acquire)) {
      return false;
    }
    if (at->second->info.kind != CallerKind::kHost) {
      LOG(WARNING) << "web0: only the startup script sends to a page";
      return false;
    }
    if (send_in_flight_ >= kHostMessageInFlightMax) {
      // The UI thread is behind: a script in a loop does not pile a megabyte
      // per message on it (1303).
      LOG(WARNING) << "web0: the messages to the pages are full, one was "
                      "dropped";
      return false;
    }
    // The entry of the ask and its post are one critical section with the
    // shutdown, as the entry of a call is (1302). The count of the messages
    // on their way rides with it, and a task that finds the UI gone still
    // counts itself out.
    ++send_in_flight_;
    if (!PostToUiLocked(ui_,
                        base::BindOnce(&HostService::RunSendOnUi, window_id,
                                       std::move(channel), std::move(bytes)))) {
      --send_in_flight_;
      return false;
    }
  }
  return true;
}

// static
void HostService::RunSendOnUi(int64_t window_id,
                              std::string channel,
                              std::vector<uint8_t> bytes) {
  HostService& service = Get();
  {
    base::AutoLock lock(service.lock_);
    if (service.send_in_flight_ > 0) {
      --service.send_in_flight_;
    }
  }
  HostUi* ui = service.CurrentUi();
  if (ui) {
    ui->SendMessage(window_id, channel, bytes);
  }
}

size_t HostService::MessageCount() const {
  base::AutoLock lock(lock_);
  return msg_li_.size();
}

void HostService::WindowEvent(int64_t window_id,
                              uint32_t generation,
                              int32_t kind,
                              const HostWindowState& state,
                              std::string title) {
  const uint32_t bit = KindBit(kind);
  if (bit == 0) {
    return;
  }
  HostEvent event;
  event.kind = kind;
  event.window_id = window_id;
  event.generation = generation;
  event.state = state;
  event.title = std::move(title);
  const int channel = ChannelOfKind(kind);
  std::vector<std::tuple<scoped_refptr<base::SequencedTaskRunner>, uint64_t,
                         uint64_t, int, uint64_t>>
      channel_post_li;
  std::vector<std::tuple<scoped_refptr<base::SequencedTaskRunner>, uint64_t,
                         uint64_t, HostEvent>>
      sequential_post_li;
  {
    base::AutoLock lock(lock_);
    for (auto& [id, subscription] : subscription_li_) {
      if (!subscription.active || subscription.closing ||
          subscription.window_id != window_id ||
          (subscription.kind_mask & bit) == 0) {
        continue;
      }
      const auto context = context_li_.find(subscription.context);
      if (context == context_li_.end() ||
          !context->second->alive->load(std::memory_order_acquire) ||
          !context->second->info.runner) {
        continue;
      }
      scoped_refptr<base::SequencedTaskRunner> runner =
          context->second->info.runner;
      const uint64_t context_id = subscription.context;
      if (channel < 0) {
        // A sequential kind: one task of its own, in the order the events
        // came, and never merged or dropped (1605).
        ++context->second->in_flight;
        sequential_post_li.emplace_back(std::move(runner), context_id, id,
                                        event);
        continue;
      }
      subscription.latest[channel] = event;
      subscription.latest_have[channel] = true;
      // The order is the one of the last update, not of the first post: the
      // cap drops the slot that holds the oldest state (1605).
      subscription.posted_seq[channel] = NextEventSeq();
      if (subscription.posted[channel]) {
        if (subscription.cap_dropped[channel]) {
          // The task in flight was marked dropped: this event makes it live
          // again, and it delivers what the slot holds.
          subscription.cap_dropped[channel] = false;
          if (context->second->dropped > 0) {
            --context->second->dropped;
          }
        }
        continue;
      }
      if (context->second->in_flight - context->second->dropped >=
          kEventDeliverMax) {
        // The runtime is at its cap: the oldest mergeable event goes, and
        // the log has it (1605). The new event still goes: a newer state of
        // a channel is the one that matters.
        DropOldestEventLocked(context_id);
      }
      subscription.posted[channel] = true;
      ++context->second->in_flight;
      channel_post_li.emplace_back(std::move(runner), context_id, id, channel,
                                    subscription.posted_seq[channel]);
    }
  }
  for (auto& [runner, context_id, id, channel_of_task, seq] : channel_post_li) {
    if (runner->PostTask(
            FROM_HERE,
            base::BindOnce(&HostService::DeliverEvent, context_id, id,
                           channel_of_task))) {
      continue;
    }
    // The sequence refused the task: no delivery waits for the slot any more,
    // so it goes, and the counts of the runtime with it.
    LOG(WARNING) << "web0: the sequence of context " << context_id
                 << " refused an event";
    base::AutoLock lock(lock_);
    const auto context = context_li_.find(context_id);
    if (context != context_li_.end() && context->second->in_flight > 0) {
      --context->second->in_flight;
    }
    const auto at = subscription_li_.find(id);
    if (at == subscription_li_.end()) {
      continue;
    }
    Subscription& entry = at->second;
    if (!entry.posted[channel_of_task] ||
        entry.posted_seq[channel_of_task] != seq) {
      continue;
    }
    entry.posted[channel_of_task] = false;
    entry.latest_have[channel_of_task] = false;
    if (entry.cap_dropped[channel_of_task]) {
      entry.cap_dropped[channel_of_task] = false;
      if (context != context_li_.end() && context->second->dropped > 0) {
        --context->second->dropped;
      }
    }
  }
  for (auto& [runner, context_id, id, event_of_task] : sequential_post_li) {
    if (runner->PostTask(
            FROM_HERE,
            base::BindOnce(&HostService::DeliverSequential, context_id, id,
                           std::move(event_of_task)))) {
      continue;
    }
    LOG(WARNING) << "web0: the sequence of context " << context_id
                 << " refused an event";
    base::AutoLock lock(lock_);
    const auto context = context_li_.find(context_id);
    if (context != context_li_.end() && context->second->in_flight > 0) {
      --context->second->in_flight;
    }
  }
}

bool HostService::DropOldestEventLocked(uint64_t context) {
  // `lock_` is held: the oldest mergeable event of the context, in the order
  // of its last update, is the one the cap drops (1605). A slot already
  // dropped is no candidate, and neither is a sequential event: the events of
  // that kind never drop.
  Subscription* oldest = nullptr;
  int oldest_channel = -1;
  uint64_t oldest_seq = 0;
  size_t subscriptions = 0;
  for (auto& [id, subscription] : subscription_li_) {
    if (subscription.context != context) {
      continue;
    }
    ++subscriptions;
    for (int channel = 0; channel < kEventChannelCount; ++channel) {
      if (!subscription.posted[channel] || subscription.cap_dropped[channel]) {
        continue;
      }
      if (oldest && subscription.posted_seq[channel] >= oldest_seq) {
        continue;
      }
      oldest = &subscription;
      oldest_channel = channel;
      oldest_seq = subscription.posted_seq[channel];
    }
  }
  const auto context_at = context_li_.find(context);
  if (!oldest) {
    // Only sequential events wait: the cap has nothing mergeable to drop, and
    // the new event goes all the same. One line every few seconds, for a
    // runtime that posts only sequential events.
    const base::TimeTicks now = base::TimeTicks::Now();
    if (last_spill_log_.is_null() ||
        now - last_spill_log_ >= base::Seconds(10)) {
      last_spill_log_ = now;
      LOG(WARNING) << "web0: the events of context " << context
                   << " are over their cap and the " << subscriptions
                   << " subscription(s) of it hold no mergeable event; the "
                      "new one goes";
    }
    return false;
  }
  oldest->cap_dropped[oldest_channel] = true;
  if (context_at != context_li_.end()) {
    ++context_at->second->dropped;
  }
  LOG(WARNING) << "web0: the events of context " << context
               << " are over their cap; the oldest of " << subscriptions
               << " subscription(s) went";
  return true;
}

// static
void HostService::DeliverEvent(uint64_t context_id,
                               uint64_t subscription,
                               int channel) {
  HostService& service = Get();
  HostEventCallback cb;
  HostEvent event;
  void* dispatch = nullptr;
  EventDeliverFn deliver = nullptr;
  {
    base::AutoLock lock(service.lock_);
    const auto context = service.context_li_.find(context_id);
    if (context != service.context_li_.end() && context->second->in_flight > 0) {
      // Every posted task counts out here, the one the cap dropped included:
      // its run delivers nothing and the slot stops waiting. A subscription
      // that went took its dropped count with it, so the count stays inside
      // the tasks that are left.
      --context->second->in_flight;
      context->second->dropped =
          std::min(context->second->dropped, context->second->in_flight);
    }
    const auto at = service.subscription_li_.find(subscription);
    if (at == service.subscription_li_.end()) {
      return;
    }
    Subscription& entry = at->second;
    if (entry.cap_dropped[channel]) {
      // The slot the cap marked dropped and no event revived since: this task
      // delivers nothing, and the slot stops waiting.
      entry.cap_dropped[channel] = false;
      entry.posted[channel] = false;
      entry.latest_have[channel] = false;
      if (context != service.context_li_.end() &&
          context->second->dropped > 0) {
        --context->second->dropped;
      }
      return;
    }
    if (!entry.active || !entry.posted[channel] || !entry.latest_have[channel]) {
      if (entry.posted[channel]) {
        entry.posted[channel] = false;
        entry.latest_have[channel] = false;
      }
      return;
    }
    event = entry.latest[channel];
    entry.latest_have[channel] = false;
    entry.posted[channel] = false;
    cb = entry.cb;
    if (context != service.context_li_.end() &&
        context->second->alive->load(std::memory_order_acquire)) {
      dispatch = context->second->info.dispatch;
      deliver = context->second->info.deliver;
    }
  }
  if (cb.call && deliver) {
    deliver(dispatch, cb, event);
  }
}

// static
void HostService::DeliverSequential(uint64_t context_id,
                                    uint64_t subscription,
                                    HostEvent event) {
  HostService& service = Get();
  HostEventCallback cb;
  void* dispatch = nullptr;
  EventDeliverFn deliver = nullptr;
  {
    base::AutoLock lock(service.lock_);
    const auto context = service.context_li_.find(context_id);
    if (context != service.context_li_.end() && context->second->in_flight > 0) {
      --context->second->in_flight;
      context->second->dropped =
          std::min(context->second->dropped, context->second->in_flight);
    }
    const auto at = service.subscription_li_.find(subscription);
    if (at == service.subscription_li_.end() || !at->second.active) {
      return;
    }
    cb = at->second.cb;
    if (context != service.context_li_.end() &&
        context->second->alive->load(std::memory_order_acquire)) {
      dispatch = context->second->info.dispatch;
      deliver = context->second->info.deliver;
    }
  }
  if (cb.call && deliver) {
    deliver(dispatch, cb, event);
  }
}

void HostService::WindowClosed(int64_t window_id, uint32_t generation) {
  // The closed event goes first, and the subscriptions go after it: both are
  // tasks of the runner of their context, which keeps the order.
  WindowEvent(window_id, generation, WEB0_PL_EVENT_CLOSED, HostWindowState());
  std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>, uint64_t>>
      post_li;
  std::vector<HostEventCallback> drop_li;
  {
    base::AutoLock lock(lock_);
    for (auto it = subscription_li_.begin(); it != subscription_li_.end();) {
      if (it->second.window_id != window_id) {
        ++it;
        continue;
      }
      // No event of another kind follows `closed`, which is queued already:
      // the flag and the removal are one critical section.
      it->second.closing = true;
      const auto context = context_li_.find(it->second.context);
      if (context != context_li_.end() && context->second->info.runner &&
          context->second->alive->load(std::memory_order_acquire)) {
        post_li.emplace_back(context->second->info.runner, it->first);
        ++it;
        continue;
      }
      if (!it->second.dropped) {
        it->second.dropped = true;
        drop_li.push_back(it->second.cb);
      }
      it = subscription_li_.erase(it);
    }
  }
  for (auto& [runner, id] : post_li) {
    runner->PostTask(FROM_HERE,
                     base::BindOnce(&HostService::CloseSubscription, id));
  }
  for (const HostEventCallback& cb : drop_li) {
    DropCallback(cb);
  }
}

// static
void HostService::CloseSubscription(uint64_t subscription) {
  HostService& service = Get();
  HostEventCallback cb;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.subscription_li_.find(subscription);
    if (at == service.subscription_li_.end()) {
      return;
    }
    cb = at->second.cb;
    at->second.dropped = true;
    service.subscription_li_.erase(at);
  }
  // The window is gone: the callback data goes on the thread of the context,
  // after the closed event that went first.
  DropCallback(cb);
}

void HostService::RequestClose(int64_t window_id,
                               uint32_t generation,
                               const HostWindowState& state,
                               CloseDecided done) {
  // On the UI thread: the ask and its deadline post through the UI side, and
  // the answer runs where the caller asked.
  std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>, uint64_t>>
      post_li;
  const uint64_t request = NextId();
  CloseDecided immediate;
  {
    base::AutoLock lock(lock_);
    CloseRequest ask;
    ask.window_id = window_id;
    ask.generation = generation;
    ask.state = state;
    ask.done = std::move(done);
    const uint32_t bit = 1u << WEB0_PL_EVENT_CLOSE;
    for (auto& [id, subscription] : subscription_li_) {
      if (!subscription.active || subscription.closing ||
          subscription.window_id != window_id ||
          (subscription.kind_mask & bit) == 0) {
        continue;
      }
      // The ask holds its own turn: a close ask is never merged with another
      // one, and it waits for every subscriber it went to.
      ++ask.pending;
      const auto context = context_li_.find(subscription.context);
      if (context == context_li_.end() ||
          !context->second->alive->load(std::memory_order_acquire) ||
          !context->second->info.runner) {
        --ask.pending;
        continue;
      }
      post_li.emplace_back(context->second->info.runner, id);
    }
    if (ask.pending == 0) {
      immediate = std::move(ask.done);
    } else {
      close_li_.emplace(request, std::move(ask));
    }
  }
  if (immediate) {
    // Nobody can prevent this close: the window closes now. The callback of
    // the caller runs outside the lock, for it may call back into the service.
    std::move(immediate).Run(true);
    return;
  }
  HostUi* ui = CurrentUi();
  if (!ui) {
    DecideClose(request);
    return;
  }
  for (auto& [runner, id] : post_li) {
    runner->PostTask(
        FROM_HERE, base::BindOnce(&HostService::DeliverCloseEvent, id, request));
  }
  // The deadline: a subscriber that never answers keeps the window no longer
  // than this. The decision reads the flag the subscribers set, so a prevent
  // that lands before the decision still holds the window.
  if (!ui->PostDelayedToUi(
          base::BindOnce(&HostService::DecideClose, request),
          base::Seconds(2))) {
    // The UI refused the deadline: the ask decides now, with the flags the
    // subscribers set so far, as if the deadline came first.
    DecideClose(request);
  }
}

// static
void HostService::DeliverCloseEvent(uint64_t subscription, uint64_t request) {
  // On the runner of the context of the subscription, as any event is. The
  // event carries the ask, whose prevent() the callback of the page may call;
  // the callback having run is reported to the UI thread after it returned.
  HostService& service = Get();
  HostEventCallback cb;
  HostEvent event;
  void* dispatch = nullptr;
  EventDeliverFn deliver = nullptr;
  bool live = false;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.subscription_li_.find(subscription);
    const auto ask = service.close_li_.find(request);
    if (at == service.subscription_li_.end() || ask == service.close_li_.end()) {
      // Unsubscribed, or the ask was decided: nobody waits for this run.
      return;
    }
    if (!at->second.active) {
      return;
    }
    live = true;
    event.kind = WEB0_PL_EVENT_CLOSE;
    event.window_id = ask->second.window_id;
    event.generation = ask->second.generation;
    event.state = ask->second.state;
    event.request = request;
    cb = at->second.cb;
    const auto context = service.context_li_.find(at->second.context);
    if (context != service.context_li_.end() &&
        context->second->alive->load(std::memory_order_acquire)) {
      dispatch = context->second->info.dispatch;
      deliver = context->second->info.deliver;
    }
  }
  if (live && cb.call && deliver) {
    deliver(dispatch, cb, event);
  }
  // The callback ran, on the thread of its context: the ask may be decided
  // once the last of them reports back. The post and the shutdown are one
  // critical section, so a UI side that went takes no task of a dead pointer.
  base::AutoLock lock(service.lock_);
  service.PostToUiLocked(
      service.ui_, base::BindOnce(&HostService::CloseCallbackDone, request));
}

// static
void HostService::PreventClose(uint64_t request) {
  HostService& service = Get();
  base::AutoLock lock(service.lock_);
  const auto at = service.close_li_.find(request);
  if (at != service.close_li_.end() && !at->second.decided) {
    at->second.prevented = true;
  }
}

// static
void HostService::CloseCallbackDone(uint64_t request) {
  HostService& service = Get();
  bool last = false;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.close_li_.find(request);
    if (at == service.close_li_.end() || at->second.decided) {
      return;
    }
    // Every delivery reported counts once, whether its callback stopped its
    // own subscription under the call or not.
    last = at->second.pending > 0 && --at->second.pending == 0;
  }
  if (last) {
    DecideClose(request);
  }
}

// static
void HostService::DecideClose(uint64_t request) {
  HostService& service = Get();
  CloseDecided done;
  bool allowed = true;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.close_li_.find(request);
    if (at == service.close_li_.end() || at->second.decided) {
      return;
    }
    at->second.decided = true;
    allowed = !at->second.prevented;
    done = std::move(at->second.done);
    service.close_li_.erase(at);
  }
  // On the UI thread, where the ask was made.
  std::move(done).Run(allowed);
}

}  // namespace web0
