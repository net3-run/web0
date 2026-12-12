#include "web0/plugin/plugin_context.h"

#include <string_view>

#include "base/logging.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-promise.h"
#include "web0/plugin/async_task.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

namespace {

// The wake the host hands a plugin: an id of the process, and the post of one
// poll on the sequence of its context (0306). It runs on whatever thread the
// plugin woke from.
void WakeWaker(uint64_t ctx) {
  AsyncTable::Wake(ctx);
}

}  // namespace

v8::MaybeLocal<v8::Value> PluginContext::CallFuture(web0_pl_future_t* future) {
  if (!future) {
    Throw("the plugin returned no future");
    return v8::MaybeLocal<v8::Value>();
  }
  // A future without a poll or a drop, and one of another ABI, stays with the
  // plugin: the host takes none it cannot poll, and none it cannot free.
  if (!Exact(*future) || !future->poll || !future->drop) {
    Throw("the plugin returned a future this client does not take");
    return v8::MaybeLocal<v8::Value>();
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    // The host took the future at the boundary: the allocation frees even
    // where V8 makes no promise.
    future->drop(future->data);
    return v8::MaybeLocal<v8::Value>();
  }
  // The table keeps the future while it is pending, and the promise with it: a
  // page that dropped the promise still gets its task settled.
  const uint64_t id = async_.Add(*future);
  if (id == 0) {
    future->drop(future->data);
    Throw("the plugin context is closed");
    return v8::MaybeLocal<v8::Value>();
  }
  resolver_li_[id].Reset(isolate_, resolver);
  switch (PollOnce(id, *future, /*rethrow=*/true)) {
    case PollResult::kPending:
      // The future would never be polled again: the promise fails now instead
      // of waiting for a task no thread will post.
      if (!async_.has_runner() &&
          !RejectFuture(id, "the context has no task runner", true)) {
        return v8::MaybeLocal<v8::Value>();
      }
      return resolver->GetPromise();
    case PollResult::kSettled:
      return resolver->GetPromise();
    case PollResult::kSettleFailed:
      // The refusal of V8 is the exception of the call.
      return v8::MaybeLocal<v8::Value>();
  }
  return v8::MaybeLocal<v8::Value>();
}

PluginContext::PollResult PluginContext::PollOnce(uint64_t id,
                                                  web0_pl_future_t& future,
                                                  bool rethrow) {
  // The bytes of the slots the poll reads live until it ends.
  RetainFrame retain_frame(*this);
  const web0_pl_waker_t waker = {id, &WakeWaker};
  web0_pl_slot_t ret = {};
  web0_pl_status_t status = WEB0_PL_OK;
  v8::Local<v8::Value> thrown;
  {
    // The exception of a poll is the rejection of the promise, not one of the
    // call: this TryCatch holds it, and the plugin settles nothing on its own.
    v8::TryCatch try_catch(isolate_);
    {
      v8::MicrotasksScope microtasks(context_.Get(isolate_),
                                     v8::MicrotasksScope::kDoNotRunMicrotasks);
      status = future.poll(&env_, future.data, waker, &ret);
    }
    if (try_catch.HasCaught()) {
      thrown = try_catch.Exception();
    }
  }
  // A PENDING with an exception is no pending future: the promise rejects, and
  // the settle is the outcome of this poll.
  if (thrown.IsEmpty() && status == WEB0_PL_PENDING) {
    return PollResult::kPending;
  }
  return SettleFuture(id, status, ret, thrown, rethrow)
             ? PollResult::kSettled
             : PollResult::kSettleFailed;
}

void PluginContext::PollFuture(FutureEntry& entry) {
  if (record_->closed || entry.closed.load(std::memory_order_acquire)) {
    return;
  }
  v8::Isolate* isolate = isolate_;
  // The task runs on the sequence of the context, which is the host thread
  // for the startup script: the isolate is current there only while a scope
  // of it is up (1609).
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = context_.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  const PollResult result =
      PollOnce(entry.id, entry.future, /*rethrow=*/false);
  if (result == PollResult::kPending) {
    return;
  }
  // The settle V8 refused left its exception in the catch of the settle, and no
  // promise to run a microtask for.
  if (result == PollResult::kSettleFailed) {
    return;
  }
  // The promise settled and the future went with it. The microtasks of the
  // settle run here, after every use of this context: a reentry may close it,
  // and nothing of it is touched past the checkpoint.
  v8::MicrotasksScope microtasks(context, v8::MicrotasksScope::kRunMicrotasks);
}

bool PluginContext::SettleFuture(uint64_t id,
                                 web0_pl_status_t status,
                                 const web0_pl_slot_t& ret,
                                 v8::Local<v8::Value> thrown,
                                 bool rethrow) {
  const auto at = resolver_li_.find(id);
  if (at == resolver_li_.end()) {
    return true;
  }
  const v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  // The entry goes before the promise settles: a settle runs the microtasks of
  // the page, and a call they start inserts another resolver into this table.
  at->second.Reset();
  resolver_li_.erase(at);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Value> outcome;
  bool resolved = false;
  if (!thrown.IsEmpty()) {
    outcome = thrown;
  } else if (status == WEB0_PL_OK) {
    if (ValueFromSlot(&env_, ret).ToLocal(&outcome)) {
      resolved = true;
    } else {
      outcome = ErrorOf(isolate_,
                        "the plugin returned a value this card does not take");
    }
  } else {
    outcome = ErrorOf(isolate_, StatusText(status));
  }
  const bool settled =
      SettleResolver(isolate_, context, resolver, outcome, resolved, rethrow);
  // The promise is settled: the plugin frees its allocation, once, and the
  // waker of the future names nothing from now on.
  async_.Settle(id);
  if (!settled) {
    LOG(WARNING) << "web0: the promise of a plugin future did not settle";
  }
  return settled;
}

bool PluginContext::RejectFuture(uint64_t id,
                                 std::string_view text,
                                 bool rethrow) {
  const auto at = resolver_li_.find(id);
  if (at == resolver_li_.end()) {
    return true;
  }
  const v8::Local<v8::Promise::Resolver> resolver = at->second.Get(isolate_);
  // The entry goes before the promise rejects, as the settle of a future does.
  at->second.Reset();
  resolver_li_.erase(at);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  const bool settled = SettleResolver(
      isolate_, context, resolver,
      ErrorOf(isolate_, text), /*resolved=*/false, rethrow);
  async_.Settle(id);
  if (!settled) {
    LOG(WARNING) << "web0: the promise of a plugin future did not settle";
  }
  return settled;
}

}  // namespace web0
