#include "web0/plugin/host_service.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/id.h"

namespace web0 {

namespace {

// The time a task of a plugin may take on the UI thread before the log names
// it.
constexpr base::TimeDelta kUiTaskWarnTime = base::Milliseconds(16);

web0_pl_waker_t WakerOf(const web0_pl_call_t* call) {
  if (!call) {
    return web0_pl_waker_t{};
  }
  return call->waker;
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
  Cancel cancel;
  {
    base::AutoLock lock(lock_);
    ui_ = ui;
    if (ui) {
      return;
    }
    // The client is closing: nothing waits for a UI thread that is gone.
    CancelLocked(0, &cancel);
  }
  Finish(std::move(cancel));
}

// static
void HostService::Finish(Cancel cancel) {
  for (const web0_pl_waker_t& waker : cancel.wake_li) {
    waker.wake(waker.ctx);
  }
  for (auto& [runner, cb] : cancel.drop_li) {
    DropOnRunner(std::move(runner), cb);
  }
  // SetUi(nullptr) runs on the UI thread: the answer of a close ask is at
  // home here.
  for (auto& decided : cancel.decided) {
    std::move(decided.second).Run(false);
  }
  for (auto& [runner, ui] : cancel.ui_li) {
    if (runner) {
      runner->PostTask(
          FROM_HERE,
          base::BindOnce(&HostService::DropCancelledUiCall, ui));
    } else {
      DropCancelledUiCall(ui);
    }
  }
}

void HostService::CancelSubscriptionLocked(uint64_t subscription,
                                           bool post,
                                           Cancel* out) {
  Subscription* entry = subscription_li_.Find(subscription);
  if (!entry) {
    return;
  }
  scoped_refptr<base::SequencedTaskRunner> runner;
  const auto context = context_li_.find(entry->context);
  if (post && context != context_li_.end()) {
    runner = context->second->sink.runner;
  }
  out->drop_li.emplace_back(std::move(runner), entry->cb);
  subscription_li_.Remove(subscription);
}

void HostService::CancelLocked(uint64_t id, Cancel* out) {
  // `id` 0 cancels every context: the shutdown. A context of its own cancels
  // what names it, and answers no ask of a close, which belongs to the window.
  //
  // The flat tables answer no order, and none is owed: every entry of the
  // walks below cancels itself, and the work they collect — the wakes, the
  // drops of data, the answers of the asks — names one entry of its own by id,
  // whose consumer (the waker of a context, the runner that drops, the ask
  // that decides) reads nothing but that entry. The order of the ids the
  // ordered tree used to answer named nothing (2505).
  const bool all = id == 0;
  for (auto it = call_li_.begin(); it != call_li_.end();) {
    if (!all && it->second.context != id) {
      ++it;
      continue;
    }
    if (it->second.ui) {
      int ui_expected = UiCall::kQueued;
      if (it->second.ui->state.compare_exchange_strong(ui_expected,
                                                       UiCall::kCancelled)) {
        scoped_refptr<base::SequencedTaskRunner> runner;
        const auto context = context_li_.find(it->second.context);
        if (all && context != context_li_.end()) {
          runner = context->second->sink.runner;
        }
        out->ui_li.emplace_back(std::move(runner), it->second.ui);
      }
    }
    if (!all) {
      // The flat table answers no next iterator from an erase: the walk
      // steps on its own copy, which stays valid for the erase (2505).
      call_li_.erase(it++);
      continue;
    }
    if (it->second.state == Call::kPending) {
      it->second.state = Call::kDone;
      HostResult result;
      result.status = WEB0_PL_ERR_STATE;
      it->second.result = std::move(result);
      if (it->second.waker.ctx != 0 && it->second.waker.wake) {
        out->wake_li.push_back(it->second.waker);
      }
    }
    ++it;
  }
  // A slot nobody waits for goes at once; one with a waker stays for the take
  // that follows the wake.
  if (all) {
    absl::erase_if(call_li_, [](const auto& item) {
      return item.second.waker.ctx == 0 || !item.second.waker.wake;
    });
  }
  // The subscriptions of the context, and every one of them on a shutdown.
  std::vector<uint64_t> subscription_li;
  for (const auto& [subscription, entry] : subscription_li_.entry_li()) {
    if (all || entry.context == id) {
      subscription_li.push_back(subscription);
    }
  }
  for (const uint64_t subscription : subscription_li) {
    // A context that closes drops its data where the call runs, which is its
    // own sequence; a shutdown posts it home, where that sequence still is.
    CancelSubscriptionLocked(subscription, all, out);
  }
  // The messages the context sent, and the ones on their way to it: the bytes
  // go here, on the thread that is closing (1303). A task that still names one
  // finds no entry, and drops nothing.
  absl::erase_if(msg_li_, [id, all](const auto& item) {
    return all || item.second.sender == id || item.second.target == id;
  });
  absl::erase_if(send_li_, [id, all](const auto& item) {
    return all || item.second.context == id;
  });
  if (all) {
    // The asks of a close wait for subscribers that are gone: the window
    // stays, which is the answer of a client on its way out.
    for (auto& [request, ask] : close_li_) {
      bool allowed = true;
      AskDone done;
      if (ask.ask.Decide(&allowed, &done)) {
        out->decided.emplace_back(request, std::move(done));
      }
    }
    close_li_.clear();
    // The client is going, and every context unregisters right after it: no
    // post of a page and no send of the script finds a receiver on a UI that
    // is gone, so the route goes with the cancel and every later ask fails
    // closed (2505).
    host_id_ = 0;
    page_li_.clear();
    return;
  }
  const auto at = context_li_.find(id);
  if (at == context_li_.end()) {
    return;
  }
  const ContextRecord& record = *at->second;
  if (record.kind == CallerKind::kPage) {
    // The context goes out of the list of its token alone: a same-origin
    // subframe shares the token of its top frame, and the registrations
    // that are left keep the route (2505).
    const auto page = page_li_.find({record.token_hi, record.token_lo});
    if (page != page_li_.end()) {
      std::erase(page->second, id);
      if (page->second.empty()) {
        page_li_.erase(page);
      }
    }
  }
  if (record.kind == CallerKind::kHost && host_id_ == id) {
    host_id_ = 0;
  }
  at->second->sink.alive->store(false, std::memory_order_release);
  context_li_.erase(at);
}

void HostService::PublishCapabilities(uint32_t bits) {
  base::AutoLock lock(lock_);
  cap_ = bits;
}

uint32_t HostService::Capabilities() const {
  base::AutoLock lock(lock_);
  return cap_;
}

uint64_t HostService::RegisterContext(ContextRecord record) {
  base::AutoLock lock(lock_);
  // The id is allocated under the lock, so the list of a token is in id
  // order, and the earliest registration is the smallest id — the one the
  // walk over the table named before (2505). `AllocId` is one atomic
  // fetch_add, which holds no lock of its own.
  const uint64_t id = AllocId(IdKind::kCall);
  record.id = id;
  // The route of the host channel takes the context here: the kind, the
  // deliverer and the sequence are facts of the registration, and no thread
  // writes them after it (2505). A page without a sequence, and a script
  // without a deliverer, name no receiver.
  if (record.kind == CallerKind::kHost && record.msg_deliver &&
      record.sink.runner) {
    host_id_ = id;
  }
  if (record.kind == CallerKind::kPage && record.sink.runner) {
    // A token of a top frame names every context that speaks for it, and
    // the earliest registration is the one the send names (2505).
    page_li_[{record.token_hi, record.token_lo}].push_back(id);
  }
  context_li_.emplace(id, std::make_shared<ContextRecord>(std::move(record)));
  return id;
}

// static
void HostService::NotifyKeepAlive() {
  HostService& service = Get();
  HostUi* ui = nullptr;
  {
    base::AutoLock lock(service.lock_);
    ui = service.ui_;
  }
  if (ui) {
    ui->KeepAliveChanged();
  }
}

bool HostService::AnyKeepAlive() const {
  base::AutoLock lock(lock_);
  return !keep_alive_li_.empty();
}

web0_pl_status_t HostService::KeepAliveAdd(uint64_t id) {
  bool became = false;
  {
    base::AutoLock lock(lock_);
    if (context_li_.find(id) == context_li_.end()) {
      return WEB0_PL_ERR_CLOSED;
    }
    became = keep_alive_li_.empty();
    ++keep_alive_li_[id];
  }
  // The hint says whether this call crossed zero; the UI reads the count
  // itself, so a change that raced it cannot leave a stale answer (2003).
  if (became) {
    NotifyKeepAlive();
  }
  return WEB0_PL_OK;
}

web0_pl_status_t HostService::KeepAliveRelease(uint64_t id) {
  bool went = false;
  {
    base::AutoLock lock(lock_);
    if (context_li_.find(id) == context_li_.end()) {
      return WEB0_PL_ERR_CLOSED;
    }
    const auto at = keep_alive_li_.find(id);
    if (at == keep_alive_li_.end()) {
      return WEB0_PL_OK;
    }
    if (--at->second == 0) {
      keep_alive_li_.erase(at);
      went = keep_alive_li_.empty();
    }
  }
  if (went) {
    NotifyKeepAlive();
  }
  return WEB0_PL_OK;
}

std::shared_ptr<ContextRecord> HostService::RecordOf(uint64_t id) const {
  base::AutoLock lock(lock_);
  const auto at = context_li_.find(id);
  return at == context_li_.end() ? nullptr : at->second;
}

void HostService::UnregisterContext(uint64_t id) {
  Cancel cancel;
  bool keep_alive_went = false;
  {
    base::AutoLock lock(lock_);
    if (context_li_.find(id) == context_li_.end()) {
      return;
    }
    // The demands of the context go with it: a plugin that closes without its
    // release does not hold the app up (2003).
    const auto at = keep_alive_li_.find(id);
    if (at != keep_alive_li_.end()) {
      keep_alive_li_.erase(at);
      keep_alive_went = keep_alive_li_.empty();
    }
    CancelLocked(id, &cancel);
  }
  // The data of the plugin goes back on the thread that is closing.
  Finish(std::move(cancel));
  if (keep_alive_went) {
    NotifyKeepAlive();
  }
}

std::shared_ptr<const ContextRecord> HostService::FindContext(
    uint64_t id) const {
  return RecordOf(id);
}

bool HostService::CallerOf(uint64_t id, HostCaller* out) const {
  if (!out) {
    return false;
  }
  const std::shared_ptr<const ContextRecord> context = FindContext(id);
  if (!context || !context->sink.alive->load(std::memory_order_acquire)) {
    return false;
  }
  out->kind = context->kind;
  out->window_id = 0;
  out->context = id;
  out->token_hi = context->token_hi;
  out->token_lo = context->token_lo;
  out->origin = context->origin;
  return true;
}

HostUi* HostService::CurrentUi() const {
  base::AutoLock lock(lock_);
  return ui_;
}

HostService::TaskPlan HostService::PlanToUiLocked(base::OnceClosure task) {
  // The caller holds `lock_`: the entry of a call and its post are one
  // critical section with `SetUi(nullptr)`. A task for the thread the caller
  // is on already is planned, and runs outside the lock.
  if (!ui_) {
    return TaskPlan();
  }
  if (ui_->OnUiThread()) {
    return TaskPlan{true, std::move(task)};
  }
  if (!ui_->PostToUi(std::move(task))) {
    return TaskPlan();
  }
  return TaskPlan{true, base::OnceClosure()};
}

// static
void HostService::RunTaskPlan(TaskPlan plan) {
  if (plan.task) {
    std::move(plan.task).Run();
  }
}

uint64_t HostService::AddCallLocked(uint64_t context,
                                    const web0_pl_waker_t& waker) {
  // The caller holds `lock_`, and `BeginLocked` found the context.
  const uint64_t token = AllocId(IdKind::kCall);
  // The slot is built in place and filled at once: nothing of it outlives the
  // critical section, for the wake travels by token (2505).
  Call& call = call_li_[token];
  call.context = context;
  call.waker = waker;
  return token;
}

const ContextRecord* HostService::BeginLocked(uint64_t id,
                                              HostCaller* caller,
                                              web0_pl_status_t* status) {
  // The caller holds `lock_`.
  const auto at = context_li_.find(id);
  if (at == context_li_.end() || !ui_) {
    *status = WEB0_PL_ERR_STATE;
    return nullptr;
  }
  const ContextRecord& record = *at->second;
  if (!record.sink.runner) {
    // No sequence wakes the plugin: a call that waits would wait for a wake
    // that never comes, so it is refused here (1302).
    *status = WEB0_PL_ERR_ARG;
    return nullptr;
  }
  if (caller) {
    // The identity comes from the registration: the caller struct of the
    // plugin is a shape, and its window id a hint for the host alone.
    caller->kind = record.kind;
    caller->context = id;
    caller->token_hi = record.token_hi;
    caller->token_lo = record.token_lo;
    caller->origin = record.origin;
  }
  return &record;
}

HostService::TaskPlan HostService::PostCallLocked(uint64_t token,
                                                  base::OnceClosure task) {
  // The caller holds `lock_`: the entry and the post are one critical section,
  // so a shutdown that lands between them cannot cancel the slot and then
  // have the post go out.
  TaskPlan plan = PlanToUiLocked(std::move(task));
  if (!plan.taken) {
    call_li_.erase(token);
  }
  return plan;
}

web0_pl_status_t HostService::StartOp(uint64_t context,
                                      WindowOp op,
                                      const web0_pl_call_t* call,
                                      uint64_t* out_token) {
  if (!out_token) {
    return WEB0_PL_ERR_ARG;
  }
  if (call && !Exact(*call)) {
    return WEB0_PL_ERR_ABI;
  }
  uint64_t token = 0;
  TaskPlan plan;
  {
    base::AutoLock lock(lock_);
    web0_pl_status_t refusal = WEB0_PL_OK;
    const ContextRecord* record = BeginLocked(context, &op.caller, &refusal);
    if (!record) {
      return refusal;
    }
    if (record->kind != CallerKind::kHost) {
      op.caller.window_id = 0;
    }
    token = AddCallLocked(context, WakerOf(call));
    plan = PostCallLocked(token, base::BindOnce(&HostService::RunOpOnUi, token,
                                                std::move(op)));
    if (!plan.taken) {
      return WEB0_PL_ERR_STATE;
    }
  }
  RunTaskPlan(std::move(plan));
  *out_token = token;
  return WEB0_PL_OK;
}

web0_pl_status_t HostService::TakeCall(uint64_t context,
                                       uint64_t token,
                                       HostResult* out) {
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  std::vector<ReadyCall> taken_li =
      TakeReadyCalls(context, base::span_from_ref(token));
  if (taken_li.empty()) {
    return WEB0_PL_PENDING;
  }
  if (taken_li.front().status != WEB0_PL_OK) {
    return taken_li.front().status;
  }
  *out = std::move(taken_li.front().result);
  return WEB0_PL_OK;
}

std::vector<HostService::ReadyCall> HostService::TakeReadyCalls(
    uint64_t context,
    base::span<const uint64_t> token_li) {
  // One critical section for the whole drain: the finds and the takes of the
  // ready slots are one, where a take per token took the lock once each
  // (2505). A slot that still waits stays, and names nothing in the answer.
  std::vector<ReadyCall> taken_li;
  taken_li.reserve(token_li.size());
  base::AutoLock lock(lock_);
  for (const uint64_t token : token_li) {
    const auto at = call_li_.find(token);
    if (at == call_li_.end()) {
      taken_li.push_back({token, WEB0_PL_ERR_CLOSED, {}});
      continue;
    }
    Call& call = at->second;
    if (call.context != context) {
      taken_li.push_back({token, WEB0_PL_ERR_ARG, {}});
      continue;
    }
    if (call.state == Call::kPending) {
      continue;
    }
    taken_li.push_back({token, WEB0_PL_OK, std::move(call.result)});
    call_li_.erase(at);
  }
  return taken_li;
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
    // The block of a call the UI thread never ran goes back here: one that
    // completed, or is running, frees it on the UI thread.
    if (call.state == Call::kPending) {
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
  if ((call && !Exact(*call)) || !Exact(task)) {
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
  TaskPlan plan;
  {
    base::AutoLock lock(lock_);
    web0_pl_status_t refusal = WEB0_PL_OK;
    if (!BeginLocked(context, nullptr, &refusal)) {
      return refusal;
    }
    token = AddCallLocked(context, WakerOf(call));
    call_li_[token].ui = ui;
    // The slot and its post are one critical section (1302). On a refusal the
    // block stays with the plugin, which frees it once.
    plan = PostCallLocked(
        token, base::BindOnce(&HostService::RunUiTask, token, std::move(ui)));
    if (!plan.taken) {
      return WEB0_PL_ERR_STATE;
    }
  }
  RunTaskPlan(std::move(plan));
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
    if (call.state != Call::kPending) {
      // A cancel took the slot, or an answer was written already: the result
      // goes nowhere.
      return;
    }
    call.state = Call::kDone;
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
  if (took > kUiTaskWarnTime) {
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
  const uint64_t subscription = AllocId(IdKind::kSubscription);
  TaskPlan plan;
  {
    base::AutoLock lock(lock_);
    HostCaller caller;
    web0_pl_status_t refusal = WEB0_PL_OK;
    if (!BeginLocked(context, &caller, &refusal)) {
      return refusal;
    }
    Subscription entry;
    entry.kind_mask = kind_mask;
    entry.context = context;
    entry.window_id = window_id;
    entry.cb = cb;
    subscription_li_.Add(subscription, std::move(entry));
    // The subscription and its check are one critical section: a shutdown
    // that lands between them cannot drop the data and then have the check go
    // out.
    plan = PlanToUiLocked(base::BindOnce(&HostService::CheckSubscription,
                                         subscription, std::move(caller),
                                         window_id));
    if (!plan.taken) {
      // The UI is gone: the subscription never was, and its data stays with
      // the plugin, which frees it.
      subscription_li_.Remove(subscription);
      return WEB0_PL_ERR_STATE;
    }
  }
  RunTaskPlan(std::move(plan));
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
  Cancel cancel;
  {
    base::AutoLock lock(lock_);
    Subscription* entry = subscription_li_.Find(subscription);
    if (!entry) {
      // Unsubscribed, or the context closed, while the check ran: the data
      // went with that.
      return;
    }
    if (allowed) {
      entry->active = true;
      return;
    }
    // The refusal drops the data on the thread of the context, where a value
    // of the plugin lives.
    CancelSubscriptionLocked(subscription, true, &cancel);
  }
  Finish(std::move(cancel));
}

void HostService::Unsubscribe(uint64_t context, uint64_t subscription) {
  // An id of another table names no subscription of a window (1707).
  if (IdKindOf(subscription) != IdKind::kSubscription) {
    return;
  }
  Cancel cancel;
  {
    base::AutoLock lock(lock_);
    Subscription* entry = subscription_li_.Find(subscription);
    if (!entry || entry->context != context) {
      return;
    }
    // The drop goes on the runner of the context, after the callback that may
    // be running: a callback that stops its own subscription does not free its
    // data under itself.
    CancelSubscriptionLocked(subscription, true, &cancel);
  }
  Finish(std::move(cancel));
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
bool HostService::PostHostMessage(uint64_t context, HostMessage message) {
  // A channel of absurd length is as much a burden as a body of one: the cap
  // of a message covers the bytes of the wire and the ones of the stores it
  // moves together (2002).
  std::string error;
  if (!CheckHostMessage(message.channel, MessageBytes(message), &error)) {
    LOG(WARNING) << "web0: " << error;
    return false;
  }
  const uint64_t id = AllocId(IdKind::kMessage);
  TaskPlan plan;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() ||
        !at->second->sink.alive->load(std::memory_order_acquire)) {
      return false;
    }
    // The receiver is the one context of the startup script: it is the only
    // one the posts of the pages go to (1303). The route holds the id whose
    // registration named a deliverer and a sequence, so the ask is a lookup.
    if (host_id_ == 0) {
      LOG(WARNING) << "web0: a page message found no startup script";
      return false;
    }
    const uint64_t target = host_id_;
    DeliveryBudget::Ticket ticket;
    if (!msg_budget_->TryReserve(&ticket)) {
      // The channel is full: the newest ask is the one that goes (1303).
      LOG(WARNING) << "web0: the host channel is full, a message was dropped";
      return false;
    }
    PendingHostMessage& entry = msg_li_[id];
    entry.ticket = std::move(ticket);
    entry.sender = context;
    entry.target = target;
    entry.caller.kind = at->second->kind;
    entry.caller.context = context;
    entry.caller.token_hi = at->second->token_hi;
    entry.caller.token_lo = at->second->token_lo;
    entry.caller.origin = at->second->origin;
    entry.channel = std::move(message.channel);
    entry.bytes = std::move(message.bytes);
    entry.store_li = std::move(message.store_li);
    // The entry and the post of the resolve are one critical section, as the
    // entry of a call and its post are (1302). The message waits here until
    // the resolve looked at it; the sender or the receiver closing takes it
    // out from under the task.
    plan = PlanToUiLocked(
        base::BindOnce(&HostService::RouteHostMessage, id));
    if (!plan.taken) {
      msg_li_.erase(id);
      return false;
    }
  }
  RunTaskPlan(std::move(plan));
  return true;
}

// static
void HostService::RouteHostMessage(uint64_t message) {
  // On the UI thread: the identity of the sender is a fact of this thread.
  // The find of the message, the read of the UI side and the check of the
  // receiver are one critical section, and the window the resolve answers
  // rides the delivery task: a message of this path takes the lock once here,
  // where it took it three times (2505).
  HostService& service = Get();
  HostCaller caller;
  HostUi* ui = nullptr;
  scoped_refptr<base::SequencedTaskRunner> runner;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.msg_li_.find(message);
    if (at == service.msg_li_.end()) {
      return;
    }
    caller = at->second.caller;
    ui = service.ui_;
    const auto context = service.context_li_.find(at->second.target);
    if (!ui || context == service.context_li_.end() ||
        !context->second->sink.alive->load(std::memory_order_acquire) ||
        !context->second->msg_deliver || !context->second->sink.runner) {
      // The UI went, or the sender or the receiver closed: the message went
      // with them.
      service.msg_li_.erase(at);
      return;
    }
    runner = context->second->sink.runner;
  }
  const HostSender sender = ui->SenderOf(caller);
  if (sender.window_id == 0) {
    LOG(WARNING) << "web0: a page message has no window to name";
    base::AutoLock lock(service.lock_);
    service.msg_li_.erase(message);
    return;
  }
  if (!runner->PostTask(
          FROM_HERE, base::BindOnce(&HostService::DeliverHostMessage, message,
                                    sender))) {
    // The receiver's sequence refused the task: no delivery waits for the
    // entry any more, so it goes here (1303).
    LOG(WARNING) << "web0: the sequence of the startup script refused a "
                    "message";
    base::AutoLock lock(service.lock_);
    service.msg_li_.erase(message);
  }
}

// static
void HostService::DeliverHostMessage(uint64_t message, HostSender sender) {
  // On the runner of the startup script. The entry is taken out first: a
  // close that lands under the call finds no message to erase (1303).
  HostService& service = Get();
  HostMessage out;
  std::shared_ptr<ContextRecord> record;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.msg_li_.find(message);
    if (at == service.msg_li_.end()) {
      return;
    }
    const auto context = service.context_li_.find(at->second.target);
    if (context == service.context_li_.end() ||
        !context->second->sink.alive->load(std::memory_order_acquire)) {
      service.msg_li_.erase(at);
      return;
    }
    out.window_id = sender.window_id;
    out.generation = sender.generation;
    out.channel = std::move(at->second.channel);
    out.bytes = std::move(at->second.bytes);
    out.store_li = std::move(at->second.store_li);
    record = context->second;
    service.msg_li_.erase(at);
  }
  DeliverOnRunner(std::move(record), std::move(out));
}

// static
void HostService::DeliverOnRunner(std::shared_ptr<ContextRecord> record,
                                  HostMessage message) {
  // On the runner of the receiver: the deliverer checks its own life, as the
  // deliverer of an event does (1303, 2002).
  if (!record->sink.alive->load(std::memory_order_acquire) ||
      !record->msg_deliver) {
    return;
  }
  record->msg_deliver(record->sink.dispatch, message);
}

// static
bool HostService::DeliverToPage(uint64_t token_hi,
                                uint64_t token_lo,
                                HostMessage message) {
  // On the UI thread, from the send of the startup script (2002). The page of
  // the token is the one whose main frame committed it: the index of the
  // registrations names its context, and the delivery is one task for the
  // thread of the frame.
  HostService& service = Get();
  std::shared_ptr<ContextRecord> record;
  {
    base::AutoLock lock(service.lock_);
    const auto page = service.page_li_.find({token_hi, token_lo});
    if (page != service.page_li_.end()) {
      // The earliest registration of the token that is still alive takes the
      // send, as the walk over the registrations answered before (2505). A
      // name of the list whose context is gone goes out here, and a list
      // that emptied goes with its key.
      std::vector<uint64_t>& id_li = page->second;
      size_t at = 0;
      while (at < id_li.size()) {
        const auto context = service.context_li_.find(id_li[at]);
        if (context == service.context_li_.end() ||
            !context->second->sink.alive->load(std::memory_order_acquire)) {
          id_li.erase(id_li.begin() + at);
          continue;
        }
        record = context->second;
        break;
      }
      if (id_li.empty()) {
        service.page_li_.erase(page);
      }
    }
  }
  if (!record) {
    LOG(WARNING) << "web0: a message of the startup script found no page for "
                    "its frame";
    return false;
  }
  if (!record->sink.runner->PostTask(
          FROM_HERE, base::BindOnce(&HostService::DeliverOnRunner, record,
                                    std::move(message)))) {
    LOG(WARNING) << "web0: the sequence of a page refused a message";
    return false;
  }
  return true;
}

bool HostService::SendToPage(uint64_t context,
                             int64_t window_id,
                             HostMessage message) {
  // The cap of a message covers the bytes of the wire and the ones of the
  // stores it moves together (2002).
  std::string error;
  if (!CheckHostMessage(message.channel, MessageBytes(message), &error)) {
    LOG(WARNING) << "web0: " << error;
    return false;
  }
  const uint64_t send = AllocId(IdKind::kMessage);
  TaskPlan plan;
  {
    base::AutoLock lock(lock_);
    const auto at = context_li_.find(context);
    if (at == context_li_.end() ||
        !at->second->sink.alive->load(std::memory_order_acquire)) {
      return false;
    }
    if (at->second->kind != CallerKind::kHost) {
      LOG(WARNING) << "web0: only the startup script sends to a page";
      return false;
    }
    // The slot of the message and its post are one critical section with the
    // shutdown, as the entry of a call is (1302). A send the UI side never
    // runs loses its slot with the cancel, and the count never trails.
    Send entry;
    entry.context = context;
    if (!send_budget_->TryReserve(&entry.ticket)) {
      // The UI thread is behind: a script in a loop does not pile a megabyte
      // per message on it (1303).
      LOG(WARNING) << "web0: the messages to the pages are full, one was "
                      "dropped";
      return false;
    }
    send_li_.emplace(send, std::move(entry));
    plan = PlanToUiLocked(base::BindOnce(&HostService::RunSendOnUi, send,
                                         window_id, std::move(message)));
    if (!plan.taken) {
      send_li_.erase(send);
      return false;
    }
  }
  RunTaskPlan(std::move(plan));
  return true;
}

// static
void HostService::RunSendOnUi(uint64_t send,
                              int64_t window_id,
                              HostMessage message) {
  HostService& service = Get();
  HostUi* ui = nullptr;
  {
    base::AutoLock lock(service.lock_);
    if (service.send_li_.erase(send) == 0) {
      // The client went, or the sender closed: the message goes with them.
      return;
    }
    ui = service.ui_;
  }
  if (ui) {
    ui->SendMessage(window_id, std::move(message));
  }
  // The ticket of the entry went with the erase: the slot is out.
}

size_t HostService::MessageCount() const {
  base::AutoLock lock(lock_);
  return msg_li_.size();
}

size_t HostService::SendCount() const {
  return send_budget_->in_flight();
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
                         HostEvent, DeliveryBudget::Ticket>>
      sequential_post_li;
  {
    base::AutoLock lock(lock_);
    subscription_li_.Publish(
        bit, event,
        [&](uint64_t id, Subscription& subscription, const HostEvent& heard) {
          if (!subscription.active || subscription.closing ||
              subscription.window_id != window_id) {
            return;
          }
          const auto context = context_li_.find(subscription.context);
          if (context == context_li_.end() ||
              !context->second->sink.alive->load(std::memory_order_acquire) ||
              !context->second->sink.runner) {
            return;
          }
          scoped_refptr<base::SequencedTaskRunner> runner =
              context->second->sink.runner;
          const uint64_t context_id = subscription.context;
          scoped_refptr<DeliveryBudget> budget = context->second->budget;
          if (channel < 0) {
            // A sequential kind: one task of its own, in the order the events
            // came, and never merged or dropped (1605).
            DeliveryBudget::Ticket ticket;
            budget->Reserve(&ticket);
            sequential_post_li.emplace_back(std::move(runner), id, heard,
                                            std::move(ticket));
            return;
          }
          subscription.latest[channel] = heard;
          subscription.latest_have[channel] = true;
          // The order is the one of the last update, not of the first post:
          // the cap drops the slot that holds the oldest state (1605).
          subscription.seq[channel] = NextEventSeq();
          DeliveryBudget::Ticket& slot = subscription.ticket[channel];
          if (slot.active()) {
            if (slot.dropped()) {
              // The task in flight was marked dropped: this event makes it
              // live again, and it delivers what the slot holds.
              slot.Revive();
            }
            return;
          }
          if (!budget->TryReserve(&slot)) {
            // The runtime is at its cap: the oldest mergeable event goes, and
            // the log has it (1605). The new event still goes: a newer state of
            // a channel is the one that matters.
            DropOldestEventLocked(context_id);
            budget->Reserve(&slot);
          }
          channel_post_li.emplace_back(std::move(runner), context_id, id,
                                       channel, subscription.seq[channel]);
        });
  }
  for (auto& [runner, context_id, id, channel_of_task, seq] : channel_post_li) {
    if (!runner->PostTask(
            FROM_HERE,
            base::BindOnce(&HostService::DeliverEvent, id, channel_of_task))) {
      // The sequence refused the task: no delivery waits for the slot any
      // more, so it goes, and the count of the budget with it.
      LOG(WARNING) << "web0: the sequence of context " << context_id
                   << " refused an event";
      base::AutoLock lock(lock_);
      Subscription* entry = subscription_li_.Find(id);
      if (!entry || !entry->ticket[channel_of_task].active() ||
          entry->seq[channel_of_task] != seq) {
        continue;
      }
      entry->ticket[channel_of_task].Reset();
      entry->latest_have[channel_of_task] = false;
      continue;
    }
  }
  for (auto& [runner, id, event_of_task, ticket] : sequential_post_li) {
    if (runner->PostTask(FROM_HERE,
                         base::BindOnce(&HostService::DeliverSequential, id,
                                        std::move(event_of_task),
                                        std::move(ticket)))) {
      continue;
    }
    // The refused task went with its ticket: the count is out already.
    LOG(WARNING) << "web0: the sequence of a context refused an event";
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
  for (auto& [id, subscription] : subscription_li_.entry_li()) {
    if (subscription.context != context) {
      continue;
    }
    ++subscriptions;
    for (int channel = 0; channel < kEventChannelCount; ++channel) {
      const DeliveryBudget::Ticket& slot = subscription.ticket[channel];
      if (!slot.active() || slot.dropped()) {
        continue;
      }
      if (oldest && subscription.seq[channel] >= oldest_seq) {
        continue;
      }
      oldest = &subscription;
      oldest_channel = channel;
      oldest_seq = subscription.seq[channel];
    }
  }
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
  oldest->ticket[oldest_channel].MarkDropped();
  LOG(WARNING) << "web0: the events of context " << context
               << " are over their cap; the oldest of " << subscriptions
               << " subscription(s) went";
  return true;
}

// static
void HostService::DeliverEvent(uint64_t subscription, int channel) {
  HostService& service = Get();
  HostEventCallback cb;
  HostEvent event;
  EventSink<HostEventCallback, HostEvent> sink;
  {
    base::AutoLock lock(service.lock_);
    Subscription* entry = service.subscription_li_.Find(subscription);
    if (!entry) {
      return;
    }
    DeliveryBudget::Ticket& slot = entry->ticket[channel];
    const bool dropped = slot.dropped();
    // Every posted task counts out here, the one the cap dropped included:
    // its run delivers nothing and the slot stops waiting.
    slot.Reset();
    if (dropped) {
      entry->latest_have[channel] = false;
      return;
    }
    if (!entry->active || !entry->latest_have[channel]) {
      return;
    }
    event = entry->latest[channel];
    entry->latest_have[channel] = false;
    cb = entry->cb;
    const auto context = service.context_li_.find(entry->context);
    if (context != service.context_li_.end()) {
      sink = context->second->sink;
    }
  }
  if (cb.call) {
    SendOnSink(sink, cb, event);
  }
}

// static
void HostService::DeliverSequential(uint64_t subscription,
                                    HostEvent event,
                                    DeliveryBudget::Ticket ticket) {
  HostService& service = Get();
  HostEventCallback cb;
  EventSink<HostEventCallback, HostEvent> sink;
  {
    base::AutoLock lock(service.lock_);
    Subscription* entry = service.subscription_li_.Find(subscription);
    if (!entry || !entry->active) {
      return;
    }
    cb = entry->cb;
    const auto context = service.context_li_.find(entry->context);
    if (context != service.context_li_.end()) {
      sink = context->second->sink;
    }
  }
  if (cb.call) {
    SendOnSink(sink, cb, event);
  }
  // `ticket` counts the slot out when this task is gone, where it ran or not.
}

void HostService::WindowClosed(int64_t window_id, uint32_t generation) {
  // The closed event goes first, and the subscriptions go after it: both are
  // tasks of the runner of their context, which keeps the order.
  WindowEvent(window_id, generation, WEB0_PL_EVENT_CLOSED, HostWindowState());
  std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>, uint64_t>>
      post_li;
  std::vector<uint64_t> gone_li;
  std::vector<HostEventCallback> drop_li;
  {
    base::AutoLock lock(lock_);
    for (auto& [id, entry] : subscription_li_.entry_li()) {
      if (entry.window_id != window_id) {
        continue;
      }
      // No event of another kind follows `closed`, which is queued already:
      // the flag and the removal are one critical section.
      entry.closing = true;
      const auto context = context_li_.find(entry.context);
      if (context != context_li_.end() && context->second->sink.runner &&
          context->second->sink.alive->load(std::memory_order_acquire)) {
        post_li.emplace_back(context->second->sink.runner, id);
        continue;
      }
      if (entry.cb.drop) {
        drop_li.push_back(entry.cb);
      }
      gone_li.push_back(id);
    }
    for (const uint64_t id : gone_li) {
      subscription_li_.Remove(id);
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
    Subscription* entry = service.subscription_li_.Find(subscription);
    if (!entry) {
      return;
    }
    cb = entry->cb;
    service.subscription_li_.Remove(subscription);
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
  const uint64_t request = AllocId(IdKind::kAsk);
  CloseDecided immediate;
  {
    base::AutoLock lock(lock_);
    CloseRequest ask;
    ask.window_id = window_id;
    ask.generation = generation;
    ask.state = state;
    ask.ask.done = std::move(done);
    const uint32_t bit = 1u << WEB0_PL_EVENT_CLOSE;
    subscription_li_.Publish(bit, [&](uint64_t id, Subscription& entry) {
      if (!entry.active || entry.closing || entry.window_id != window_id) {
        return;
      }
      const auto context = context_li_.find(entry.context);
      if (context == context_li_.end() ||
          !context->second->sink.alive->load(std::memory_order_acquire) ||
          !context->second->sink.runner) {
        return;
      }
      // The ask holds its own turn: a close ask is never merged with another
      // one, and it waits for every subscriber it went to.
      ask.ask.AddPending();
      post_li.emplace_back(context->second->sink.runner, id);
    });
    if (ask.ask.pending() == 0) {
      immediate = std::move(ask.ask.done);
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
        FROM_HERE,
        base::BindOnce(&HostService::DeliverCloseEvent, id, request));
  }
  // The deadline: a subscriber that never answers keeps the window no longer
  // than this. The decision reads the flag the subscribers set, so a prevent
  // that lands before the decision still holds the window.
  if (!ui->PostDelayedToUi(
          base::BindOnce(&HostService::DecideClose, request), kAskTimeout)) {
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
  EventSink<HostEventCallback, HostEvent> sink;
  {
    base::AutoLock lock(service.lock_);
    Subscription* entry = service.subscription_li_.Find(subscription);
    const auto ask = service.close_li_.find(request);
    if (!entry || ask == service.close_li_.end() || !entry->active) {
      // Unsubscribed, or the ask was decided: nobody waits for this run.
      return;
    }
    event.kind = WEB0_PL_EVENT_CLOSE;
    event.window_id = ask->second.window_id;
    event.generation = ask->second.generation;
    event.state = ask->second.state;
    event.request = request;
    cb = entry->cb;
    const auto context = service.context_li_.find(entry->context);
    if (context != service.context_li_.end()) {
      sink = context->second->sink;
    }
  }
  if (cb.call) {
    SendOnSink(sink, cb, event);
  }
  // The callback ran, on the thread of its context: the ask may be decided
  // once the last of them reports back. The plan and the shutdown are one
  // critical section, so a UI side that went takes no task of a dead pointer.
  TaskPlan plan;
  {
    base::AutoLock lock(service.lock_);
    plan = service.PlanToUiLocked(
        base::BindOnce(&HostService::CloseCallbackDone, request));
  }
  RunTaskPlan(std::move(plan));
}

// static
void HostService::PreventClose(uint64_t request) {
  HostService& service = Get();
  base::AutoLock lock(service.lock_);
  const auto at = service.close_li_.find(request);
  if (at != service.close_li_.end() && !at->second.ask.decided()) {
    at->second.ask.Prevent();
  }
}

// static
void HostService::CloseCallbackDone(uint64_t request) {
  HostService& service = Get();
  bool last = false;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.close_li_.find(request);
    if (at == service.close_li_.end() || at->second.ask.decided()) {
      return;
    }
    // Every delivery reported counts once, whether its callback stopped its
    // own subscription under the call or not.
    last = at->second.ask.CallbackDone();
  }
  if (last) {
    DecideClose(request);
  }
}

// static
void HostService::DecideClose(uint64_t request) {
  HostService& service = Get();
  bool allowed = true;
  AskDone done;
  {
    base::AutoLock lock(service.lock_);
    const auto at = service.close_li_.find(request);
    if (at == service.close_li_.end() ||
        !at->second.ask.Decide(&allowed, &done)) {
      return;
    }
    service.close_li_.erase(at);
  }
  // On the UI thread, where the ask was made.
  std::move(done).Run(allowed);
}

}  // namespace web0
