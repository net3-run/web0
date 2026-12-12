#include "web0/client/lifecycle.h"

#include "base/no_destructor.h"

namespace web0 {

namespace {

// The closed vocabulary of `on` of `web0:app` (1604), with the kind each name
// carries. An unknown name is a TypeError at the call, never a silent
// subscription to nothing.
constexpr struct {
  std::string_view name;
  AppEventKind kind;
} kAppEventNameLi[] = {
    {"before_quit", AppEventKind::kBeforeQuit},
    {"window_all_closed", AppEventKind::kWindowAllClosed},
    {"new_window", AppEventKind::kNewWindow},
    {"unresponsive", AppEventKind::kUnresponsive},
    {"error", AppEventKind::kError},
};

}  // namespace

void KeepAlive::Add(KeepAliveSource source) {
  bits_ |= static_cast<uint32_t>(source);
}

void KeepAlive::Release(KeepAliveSource source) {
  bits_ &= ~static_cast<uint32_t>(source);
}

KeepAlive& ProcessKeepAlive() {
  // A function-local static of a trivially destructible type is exactly what
  // base::NoDestructor refuses to hold, and it needs no destructor of its own.
  static KeepAlive keep_alive;
  return keep_alive;
}

bool PendingAsk::Answer(bool open) {
  if (state_ != State::kPending) {
    return false;
  }
  state_ = open ? State::kOpen : State::kBlocked;
  return true;
}

bool PendingAsk::Timeout() {
  if (state_ != State::kPending) {
    return false;
  }
  state_ = State::kTimedOut;
  return true;
}

std::optional<AppEventKind> AppEventOfName(std::string_view name) {
  for (const auto& entry : kAppEventNameLi) {
    if (entry.name == name) {
      return entry.kind;
    }
  }
  return std::nullopt;
}

std::string_view AppEventName(AppEventKind kind) {
  for (const auto& entry : kAppEventNameLi) {
    if (entry.kind == kind) {
      return entry.name;
    }
  }
  return std::string_view();
}

AppEvents::AppEvents() = default;
AppEvents::~AppEvents() = default;

AppEvents& AppEvents::Get() {
  static base::NoDestructor<AppEvents> events;
  return *events;
}

void AppEvents::SetSink(AppEventSink sink) {
  base::AutoLock lock(lock_);
  sink_ = std::move(sink);
}

void AppEvents::ClearSink() {
  std::vector<AppEventCallback> drop_li;
  {
    base::AutoLock lock(lock_);
    sink_ = AppEventSink();
    drop_li.reserve(subscription_li_.size());
    for (auto& [id, entry] : subscription_li_) {
      if (!entry.dropped) {
        entry.dropped = true;
        drop_li.push_back(entry.cb);
      }
    }
    subscription_li_.clear();
  }
  // The caller is the thread of the runtime: the functions of the callbacks
  // live on its isolate, and it is still up.
  for (const AppEventCallback& cb : drop_li) {
    cb.drop(cb.data);
  }
}

uint64_t AppEvents::Subscribe(uint32_t kind_mask, const AppEventCallback& cb) {
  base::AutoLock lock(lock_);
  if (!sink_.runner || !cb.call || cb.data == nullptr ||
      kind_mask == 0 || (kind_mask & ~kAppEventAll) != 0) {
    return 0;
  }
  const uint64_t id = next_id_++;
  subscription_li_.emplace(id, Subscription{kind_mask, cb});
  return id;
}

void AppEvents::Unsubscribe(uint64_t subscription) {
  AppEventCallback cb;
  {
    base::AutoLock lock(lock_);
    const auto at = subscription_li_.find(subscription);
    if (at == subscription_li_.end() || at->second.dropped) {
      return;
    }
    cb = at->second.cb;
    at->second.dropped = true;
    subscription_li_.erase(at);
  }
  // From the thread of the runtime, where the delivery tasks of this
  // subscription run too: one that is queued names the subscription by id and
  // finds nothing. The callback that ends its own subscription does not free
  // its data under itself, for the function is alive on the stack of the
  // delivery until the call returns.
  cb.drop(cb.data);
}

bool AppEvents::HasSubscriber(AppEventKind kind) const {
  const uint32_t bit = AppEventBit(kind);
  base::AutoLock lock(lock_);
  for (const auto& [id, entry] : subscription_li_) {
    if ((entry.kind_mask & bit) != 0) {
      return true;
    }
  }
  return false;
}

bool AppEvents::Deliver(const AppEventPayload& payload,
                        base::OnceClosure done) {
  std::vector<std::pair<scoped_refptr<base::SequencedTaskRunner>, uint64_t>>
      post_li;
  {
    base::AutoLock lock(lock_);
    if (!sink_.runner) {
      return false;
    }
    const uint32_t bit = AppEventBit(payload.kind);
    for (const auto& [id, entry] : subscription_li_) {
      if ((entry.kind_mask & bit) != 0) {
        post_li.emplace_back(sink_.runner, id);
      }
    }
  }
  if (post_li.empty()) {
    // Nobody to wait for: the caller goes on at once, from its own thread.
    if (done) {
      std::move(done).Run();
    }
    return false;
  }
  // One delivery, many callbacks: the last one that returns runs the done.
  // Both are shared, for the tasks outlive this call and may run after the
  // runtime stopped, where they find no subscription and still count.
  auto left = std::make_shared<int>(static_cast<int>(post_li.size()));
  auto done_box = std::make_shared<base::OnceClosure>(std::move(done));
  for (const auto& [runner, id] : post_li) {
    runner->PostTask(
        FROM_HERE,
        base::BindOnce(&AppEvents::DeliverTask, id, payload, done_box, left));
  }
  return true;
}

// static
void AppEvents::DeliverTask(uint64_t subscription,
                            AppEventPayload payload,
                            std::shared_ptr<base::OnceClosure> done,
                            std::shared_ptr<int> left) {
  AppEvents& events = Get();
  AppEventCallback cb;
  void* dispatch = nullptr;
  AppEventSink::DeliverFn deliver = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;

  {
    base::AutoLock lock(events.lock_);
    const auto at = events.subscription_li_.find(subscription);
    if (at != events.subscription_li_.end()) {
      cb = at->second.cb;
      alive = events.sink_.alive;
      dispatch = events.sink_.dispatch;
      deliver = events.sink_.deliver;
    }
  }
  if (alive && alive->load(std::memory_order_acquire) && cb.call && deliver) {
    deliver(dispatch, cb, payload);
  }
  if (--*left == 0 && *done) {
    std::move(*done).Run();
  }
}

uint64_t AppEvents::OpenAsk() {
  base::AutoLock lock(lock_);
  const uint64_t id = next_id_++;
  ask_li_.emplace(id, PendingAsk());
  return id;
}

bool AppEvents::AnswerAsk(uint64_t request, bool open) {
  base::AutoLock lock(lock_);
  const auto at = ask_li_.find(request);
  return at != ask_li_.end() && at->second.Answer(open);
}

bool AppEvents::TimeoutAsk(uint64_t request) {
  base::AutoLock lock(lock_);
  const auto at = ask_li_.find(request);
  return at != ask_li_.end() && at->second.Timeout();
}

std::optional<PendingAsk::State> AppEvents::AskState(uint64_t request) const {
  base::AutoLock lock(lock_);
  const auto at = ask_li_.find(request);
  if (at == ask_li_.end()) {
    return std::nullopt;
  }
  return at->second.state();
}

void AppEvents::CloseAsk(uint64_t request) {
  base::AutoLock lock(lock_);
  ask_li_.erase(request);
}

void AppEvents::Reset() {
  std::vector<AppEventCallback> drop_li;
  {
    base::AutoLock lock(lock_);
    sink_ = AppEventSink();
    drop_li.reserve(subscription_li_.size());
    for (auto& [id, entry] : subscription_li_) {
      if (!entry.dropped) {
        entry.dropped = true;
        drop_li.push_back(entry.cb);
      }
    }
    subscription_li_.clear();
    ask_li_.clear();
  }
  // As ClearSink: the data of a subscription goes once, on the thread that
  // calls this, before its isolate does.
  for (const AppEventCallback& cb : drop_li) {
    cb.drop(cb.data);
  }
}

}  // namespace web0
