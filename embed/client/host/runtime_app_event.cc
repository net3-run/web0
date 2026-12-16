#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "web0/client/host/runtime.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0::host {

namespace {

// The Error object of one uncaught error, for the `error` event (1604): the
// message, and the stack where the error carries one.
AppEventPayload ErrorPayloadOf(v8::Isolate* isolate,
                               v8::Local<v8::Context> context,
                               v8::Local<v8::Value> error) {
  AppEventPayload payload;
  payload.kind = AppEventKind::kError;
  payload.text = TextOf(isolate, error);
  // A runtime Error has no line of its own: its stack does.
  if (error->IsObject()) {
    v8::Local<v8::Value> stack;
    if (error.As<v8::Object>()
            ->Get(context, StringOf(isolate, "stack"))
            .ToLocal(&stack)) {
      payload.name = TextOf(isolate, stack);
    }
  }
  return payload;
}

// The end of one task of the runtime: the microtasks it queued settle, and
// the rejections no handler took go out (1604). A terminated isolate runs
// neither.
void AfterTask(v8::Isolate* isolate) {
  if (!isolate->IsExecutionTerminating()) {
    isolate->PerformMicrotaskCheckpoint();
  }
  if (Runtime* self = Runtime::Get()) {
    self->FlushUnhandled();
  }
}

}  // namespace

// static
void Runtime::DeliverAppEvent(void* dispatch,
                              const AppEventCallback& cb,
                              const AppEventPayload& payload) {
  auto* self = static_cast<Runtime*>(dispatch);
  if (!self || !self->alive_->load(std::memory_order_acquire) || !cb.data) {
    return;
  }
  auto* entry = static_cast<HostAppEvent*>(cb.data);
  if (entry->fn.IsEmpty()) {
    return;
  }
  v8::Isolate* isolate = self->isolate_;
  v8::Isolate::Scope isolate_scope(isolate);
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Context> context = self->context_.Get(isolate);
  if (context.IsEmpty()) {
    return;
  }
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate);
  // One event object per delivery, and where the script may answer, the
  // function of the answer carries the ask in its data, as the prevent of a
  // close ask carries it (1303, 1604).
  v8::Local<v8::Value> arg_li[2];
  int argc = 1;
  const auto text_value = [&](const std::string& text) {
    return v8::String::NewFromUtf8(isolate, text.data(),
                                   v8::NewStringType::kNormal,
                                   text.size()).ToLocalChecked();
  };
  switch (payload.kind) {
    case AppEventKind::kBeforeQuit: {
      // The exit waits while the callbacks run, and two seconds at the most:
      // the function marks the ask blocked, and the UI thread reads the
      // verdict (1604).
      arg_li[0] = v8::Object::New(isolate);
      v8::Local<v8::Function> prevent;
      if (v8::Function::New(
              context, &Runtime::AppPreventQuit,
              v8::External::New(isolate, AskData(payload.request),
                                v8::kExternalPointerTypeTagDefault))
              .ToLocal(&prevent)) {
        arg_li[1] = prevent;
        argc = 2;
      }
      break;
    }
    case AppEventKind::kWindowAllClosed:
      arg_li[0] = v8::Object::New(isolate);
      break;
    case AppEventKind::kNewWindow: {
      // What the page asked for, the opener in hand, and the answer: a set
      // of options of `open`, or null for a refusal. The page gets null from
      // its window.open either way; the window comes later, or never (1604).
      v8::Local<v8::Object> ask = v8::Object::New(isolate);
      ask->Set(context, StringOf(isolate, "url"), text_value(payload.text))
          .Check();
      ask->Set(context, StringOf(isolate, "name"), text_value(payload.name))
          .Check();
      v8::Local<v8::Object> features = v8::Object::New(isolate);
      features
          ->Set(context, StringOf(isolate, "has_width"),
                v8::Boolean::New(isolate, payload.has_width))
          .Check();
      features
          ->Set(context, StringOf(isolate, "has_height"),
                v8::Boolean::New(isolate, payload.has_height))
          .Check();
      features
          ->Set(context, StringOf(isolate, "width"),
                v8::Number::New(isolate, payload.width))
          .Check();
      features
          ->Set(context, StringOf(isolate, "height"),
                v8::Number::New(isolate, payload.height))
          .Check();
      ask->Set(context, StringOf(isolate, "features"), features).Check();
      ask
          ->Set(context, StringOf(isolate, "win"),
                web0::BuiltinWindowHandle(isolate, context, payload.window_id,
                                          payload.generation))
          .Check();
      ask
          ->Set(context, StringOf(isolate, "user_gesture"),
                v8::Boolean::New(isolate, payload.user_gesture))
          .Check();
      arg_li[0] = ask;
      v8::Local<v8::Function> answer;
      if (v8::Function::New(
              context, &Runtime::AppNewWindowAnswer,
              v8::External::New(isolate, AskData(payload.request),
                                v8::kExternalPointerTypeTagDefault))
              .ToLocal(&answer)) {
        arg_li[1] = answer;
        argc = 2;
      }
      break;
    }
    case AppEventKind::kUnresponsive: {
      // The window whose page stopped answering: with the handle in hand the
      // script may close it, or leave it be (1604).
      v8::Local<v8::Object> event = v8::Object::New(isolate);
      event
          ->Set(context, StringOf(isolate, "win"),
                web0::BuiltinWindowHandle(isolate, context, payload.window_id,
                                          payload.generation))
          .Check();
      event
          ->Set(context, StringOf(isolate, "id"),
                v8::Number::New(isolate,
                                static_cast<double>(payload.window_id)))
          .Check();
      event
          ->Set(context, StringOf(isolate, "generation"),
                v8::Number::New(isolate, payload.generation))
          .Check();
      arg_li[0] = event;
      break;
    }
    case AppEventKind::kError: {
      // An Error of the runtime's own, carrying the message and the stack of
      // the one the script let escape (1604).
      v8::Local<v8::Value> error = ErrorOf(
          text_value(payload.text.empty() ? "an uncaught error" : payload.text));
      if (!payload.name.empty()) {
        error.As<v8::Object>()
            ->Set(context, StringOf(isolate, "stack"), text_value(payload.name))
            .Check();
      }
      arg_li[0] = error;
      break;
    }
    case AppEventKind::kOpenUrl:
      // The URL the system handed the application, as the text the script
      // reads (2006). There is no ask: the link is a word, not a verdict.
      arg_li[0] = text_value(payload.text);
      break;
  }
  entry->fn.Get(isolate)
      ->Call(context, v8::Undefined(isolate), argc, arg_li)
      .IsEmpty();
  if (try_catch.HasCaught()) {
    if (!try_catch.CanContinue()) {
      // The termination of an interrupt, not an error of the script: the
      // precheck of the reload owns the isolate from here, and a report of
      // the sentinel would be noise on the output the fixtures read (2005).
      try_catch.Reset();
    } else if (payload.kind == AppEventKind::kError) {
      // An error event that throws reports no second error: the log has it.
      LOG(WARNING) << "web0: the error callback of the startup script threw";
      try_catch.Reset();
    } else {
      // What an app event callback let escape is an uncaught error like any
      // other (1604).
      self->ReportError(
          ErrorPayloadOf(isolate, context, try_catch.Exception()));
      try_catch.Reset();
    }
  }
  AfterTask(isolate);
}

void Runtime::ReportError(const AppEventPayload& payload) {
  if (!terminate_requested_.load() &&
      AppEvents::Get().HasSubscriber(AppEventKind::kError)) {
    // The delivery is a task of this thread: the callback runs on the next
    // turn, never under the code that failed (1604).
    AppEvents::Get().Deliver(payload);
    return;
  }
  // Nobody listens: the log has the error, as it had every uncaught one
  // before (1604).
  std::string text = payload.text;
  if (!payload.name.empty()) {
    text += "\n" + payload.name;
  }
  Say(text.empty() ? "an uncaught error of the startup script" : text, false,
      true);
}

void Runtime::FlushUnhandled() {
  if (reject_li_.empty() || !isolate_ || isolate_->IsExecutionTerminating()) {
    return;
  }
  std::vector<AppEventPayload> payload_li;
  payload_li.reserve(reject_li_.size());
  for (auto& reject : reject_li_) {
    payload_li.push_back(std::move(reject.payload));
  }
  reject_li_.clear();
  for (const AppEventPayload& payload : payload_li) {
    ReportError(payload);
  }
}

// static
void Runtime::OnPromiseReject(v8::PromiseRejectMessage message) {
  Runtime* self = Get();
  if (!self || !self->isolate_) {
    return;
  }
  v8::Isolate* isolate = self->isolate_;
  switch (message.GetEvent()) {
    case v8::kPromiseRejectWithNoHandler: {
      // Nobody hears the rejection yet: its error is held until a task of
      // the runtime ends, where one still unhandled goes out as an `error`
      // event (1604).
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Context> context = self->context_.Get(isolate);
      if (context.IsEmpty()) {
        return;
      }
      v8::TryCatch try_catch(isolate);
      v8::Local<v8::Value> value = message.GetValue();
      AppEventPayload payload =
          value.IsEmpty()
              ? AppEventPayload()
              : ErrorPayloadOf(isolate, context, value);
      payload.kind = AppEventKind::kError;
      if (payload.text.empty()) {
        payload.text = "a promise was rejected without a reason";
      }
      self->reject_li_.push_back(
          {v8::Global<v8::Promise>(isolate, message.GetPromise()),
           std::move(payload)});
      break;
    }
    case v8::kPromiseHandlerAddedAfterReject: {
      // A handler came late: the rejection has somebody now.
      v8::HandleScope handle_scope(isolate);
      v8::Local<v8::Promise> promise = message.GetPromise();
      std::erase_if(self->reject_li_,
                    [isolate, promise](const UnhandledReject& reject) {
                      return reject.promise.Get(isolate) == promise;
                    });
      break;
    }
    default:
      break;
  }
}

void Runtime::CallWith(const Call& call) {
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate_);
  std::vector<v8::Local<v8::Value>> arg_li;
  arg_li.reserve(call.arg_li.size());
  for (const v8::Global<v8::Value>& arg : call.arg_li) {
    arg_li.push_back(arg.Get(isolate_));
  }
  v8::Local<v8::Value> recv = v8::Undefined(isolate_);
  call.fn.Get(isolate_)
      ->Call(context, recv, arg_li.size(),
             arg_li.empty() ? nullptr : arg_li.data())
      .IsEmpty();
  if (try_catch.HasCaught()) {
    if (try_catch.CanContinue()) {
      // What a timer let escape is an uncaught error (1604): the `error`
      // subscribers hear it, or the log has it as before.
      ReportError(ErrorPayloadOf(isolate_, context, try_catch.Exception()));
    }
    // The exception that says the interrupt took the call reports no error:
    // the precheck of the reload owns the isolate from here, and the sentinel
    // stringified would be noise on the output the fixtures read (2005).
    try_catch.Reset();
  }
  // The task is over: a rejection that stayed unhandled goes out now (1604).
  FlushUnhandled();
}

}  // namespace web0::host
