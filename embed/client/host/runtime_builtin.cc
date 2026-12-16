#include <algorithm>
#include <memory>
#include <utility>

#include "base/timer/timer.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-primitive.h"
#include "web0/client/host/runtime.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0::host {

int Runtime::AddTimer(const v8::FunctionCallbackInfo<v8::Value>& info,
                      bool interval) {
  if (isolate_->IsExecutionTerminating()) {
    return 0;
  }
  v8::Local<v8::Context> context = isolate_->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    ThrowType(isolate_, "wants a function as the first argument");
    return 0;
  }
  int32_t delay = 0;
  if (info.Length() > 1 && !info[1]->Int32Value(context).To(&delay)) {
    // `valueOf` threw: the exception is the answer, and no timer is set.
    return 0;
  }
  delay = std::max<int32_t>(delay, 0);
  if (interval) {
    // A repeating timer of no delay would spin the thread.
    delay = std::max(delay, 1);
  }
  const int id = next_id_++;
  auto call = std::make_unique<Call>();
  call->fn.Reset(isolate_, info[0].As<v8::Function>());
  for (int at = 2; at < info.Length(); ++at) {
    call->arg_li.emplace_back(isolate_, info[at]);
  }
  TimerPtr timer;
  if (interval) {
    auto repeat = std::make_unique<base::RepeatingTimer>();
    repeat->Start(FROM_HERE, base::Milliseconds(delay),
                  base::BindRepeating(&Runtime::FireInterval,
                                      base::Unretained(this), id));
    timer = std::move(repeat);
  } else {
    auto once = std::make_unique<base::OneShotTimer>();
    once->Start(
        FROM_HERE, base::Milliseconds(delay),
        base::BindOnce(&Runtime::FireTimeout, base::Unretained(this), id));
    timer = std::move(once);
  }
  timer_li_.emplace(id, TimerEntry{std::move(call), std::move(timer)});
  info.GetReturnValue().Set(id);
  return id;
}

void Runtime::FireTimeout(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  // The node leaves the table with its timer and its callback: a callback
  // that makes timers moves no entry under the call.
  auto node = timer_li_.extract(id);
  if (node.empty()) {
    return;
  }
  CallWith(*node.mapped().call);
}

void Runtime::FireInterval(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  const auto at = timer_li_.find(id);
  if (at == timer_li_.end()) {
    return;
  }
  Call& call = *at->second.call;
  call.firing = true;
  CallWith(call);
  call.firing = false;
  // An interval that clearInterval named under its own callback goes now.
  if (call.cleared) {
    timer_li_.erase(id);
  }
}

void Runtime::ClearTimer(int id, bool interval) {
  const auto at = timer_li_.find(id);
  // The kind is part of the id: `clearTimeout` of an interval, and the other
  // way round, names no timer.
  if (at == timer_li_.end() || at->second.is_interval() != interval) {
    return;
  }
  if (interval && at->second.call->firing) {
    // The callback is on the stack: let it finish first.
    at->second.call->cleared = true;
    return;
  }
  timer_li_.erase(at);
}

void Runtime::ConsoleInfo(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), false, false);
}

void Runtime::ConsoleWarn(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), true, false);
}

void Runtime::ConsoleError(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->Say(TextOf(info), false, true);
}

void Runtime::SetTimeout(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->AddTimer(info, false);
}

void Runtime::SetInterval(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Self(info)->AddTimer(info, true);
}

void Runtime::ClearTimeout(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  int32_t id = 0;
  if (info.Length() > 0 &&
      info[0]->Int32Value(self->isolate_->GetCurrentContext()).To(&id)) {
    self->ClearTimer(id, false);
  }
}

void Runtime::ClearInterval(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  int32_t id = 0;
  if (info.Length() > 0 &&
      info[0]->Int32Value(self->isolate_->GetCurrentContext()).To(&id)) {
    self->ClearTimer(id, true);
  }
}

void Runtime::QueueMicrotask(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    ThrowType(self->isolate_, "wants a function");
    return;
  }
  self->isolate_->GetCurrentContext()->GetMicrotaskQueue()->EnqueueMicrotask(
      self->isolate_, info[0].As<v8::Function>());
}

}  // namespace web0::host
