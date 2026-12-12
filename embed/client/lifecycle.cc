#include "web0/client/lifecycle.h"

#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "web0/plugin/id.h"

namespace web0 {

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
    drop_li.reserve(hub_.size());
    for (auto& [id, entry] : hub_.entry_li()) {
      drop_li.push_back(entry.cb);
    }
    hub_.entry_li().clear();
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
  const uint64_t id = AllocId(IdKind::kAppEvent);
  hub_.Add(id, Subscription{kind_mask, cb});
  return id;
}

void AppEvents::Unsubscribe(uint64_t subscription) {
  // An id of another table names no subscription of this hub (1707).
  if (IdKindOf(subscription) != IdKind::kAppEvent) {
    return;
  }
  AppEventCallback cb;
  {
    base::AutoLock lock(lock_);
    Subscription* entry = hub_.Find(subscription);
    if (!entry) {
      return;
    }
    cb = entry->cb;
    hub_.Remove(subscription);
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
  for (const auto& [id, entry] : hub_.entry_li()) {
    if ((entry.kind_mask & bit) != 0) {
      return true;
    }
  }
  return false;
}

bool AppEvents::Deliver(const AppEventPayload& payload,
                        base::OnceClosure done) {
  std::vector<uint64_t> post_li;
  scoped_refptr<base::SequencedTaskRunner> runner;
  {
    base::AutoLock lock(lock_);
    if (!sink_.runner) {
      return false;
    }
    runner = sink_.runner;
    // One traversal: the subscriptions that hear the kind, and whether there
    // is one at all.
    hub_.Publish(AppEventBit(payload.kind), payload,
                 [&post_li](uint64_t id, Subscription&, const auto&) {
                   post_li.push_back(id);
                 });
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
  for (const uint64_t id : post_li) {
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
  AppEventSink sink;
  {
    base::AutoLock lock(events.lock_);
    const Subscription* at = events.hub_.Find(subscription);
    if (at) {
      cb = at->cb;
      sink = events.sink_;
    }
  }
  if (cb.call) {
    SendOnSink(sink, cb, payload);
  }
  if (--*left == 0 && *done) {
    std::move(*done).Run();
  }
}

uint64_t AppEvents::OpenAsk() {
  base::AutoLock lock(lock_);
  const uint64_t id = AllocId(IdKind::kAsk);
  ask_.Open(id);
  return id;
}

bool AppEvents::AnswerAsk(uint64_t request, bool open) {
  base::AutoLock lock(lock_);
  return ask_.Answer(request, open);
}

bool AppEvents::TimeoutAsk(uint64_t request) {
  base::AutoLock lock(lock_);
  return ask_.Timeout(request);
}

std::optional<PendingAsk::State> AppEvents::AskState(uint64_t request) const {
  base::AutoLock lock(lock_);
  return ask_.State(request);
}

void AppEvents::CloseAsk(uint64_t request) {
  base::AutoLock lock(lock_);
  ask_.Close(request);
}

void AppEvents::Reset() {
  std::vector<AppEventCallback> drop_li;
  {
    base::AutoLock lock(lock_);
    sink_ = AppEventSink();
    drop_li.reserve(hub_.size());
    for (auto& [id, entry] : hub_.entry_li()) {
      drop_li.push_back(entry.cb);
    }
    hub_.entry_li().clear();
    ask_.Clear();
  }
  // As ClearSink: the data of a subscription goes once, on the thread that
  // calls this, before its isolate does.
  for (const AppEventCallback& cb : drop_li) {
    cb.drop(cb.data);
  }
}

}  // namespace web0
