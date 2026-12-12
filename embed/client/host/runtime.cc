#include "web0/client/host/runtime.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/notreached.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "gin/public/v8_platform.h"
#include "url/origin.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-message.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/plugin/cap.h"
#include "web0/client/config.h"
#include "web0/client/host/module_loader.h"
#include "web0/client/site.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"

namespace web0::host {

namespace {

// The words the call sites of the runtime share.
constexpr char kScriptGone[] = "the startup script is gone";
constexpr char kNoSuchExport[] = "the module of the client has no such export";

// The data of the answer and the prevent of an ask: the word a script holds,
// without the kind, for the external pointer of V8 holds a canonical address
// and an id of the process is no address (1707).
void* AskData(uint64_t request) {
  return reinterpret_cast<void*>(static_cast<uintptr_t>(IdNumber(request)));
}

uint64_t AskOf(v8::Local<v8::Data> data) {
  return IdOf(IdKind::kAsk,
               reinterpret_cast<uintptr_t>(
                   data.As<v8::External>()->Value(
                       v8::kExternalPointerTypeTagDefault)));
}

// The text of an error, with the file and the line where it was made.
std::string Describe(v8::Isolate* isolate,
                     v8::Local<v8::Context> context,
                     v8::Local<v8::Value> error) {
  std::string text = TextOf(isolate, error);
  v8::Local<v8::Message> message = v8::Exception::CreateMessage(isolate, error);
  if (message.IsEmpty()) {
    return text;
  }
  const int line = message->GetLineNumber(context).FromMaybe(0);
  const std::string from = TextOf(isolate, message->GetScriptResourceName());
  if (line > 0 && !from.empty() && from != "undefined") {
    text += " (" + from + ":" + std::to_string(line) + ")";
    return text;
  }
  // A runtime Error has no line of its own: its stack does.
  if (error->IsObject()) {
    v8::Local<v8::Value> stack;
    if (error.As<v8::Object>()
            ->Get(context, StringOf(isolate, "stack"))
            .ToLocal(&stack)) {
      const std::string trace = TextOf(isolate, stack);
      if (!trace.empty()) {
        text += "\n" + trace;
      }
    }
  }
  return text;
}

// One subscription of the startup script to an app event (1604). The hub of
// the events holds it by the pointer, and its drop is the only owner, as the
// events of a window are.
struct HostAppEvent {
  v8::Global<v8::Function> fn;
};

// The marker of a subscription of the startup script to an app event: the
// deliveries go through Runtime::DeliverAppEvent, where the scopes of the
// runtime are up.
void HostAppEventMarker(void* /* data */, const AppEventPayload& /* payload */) {
  NOTREACHED() << "the app events of the startup script go through its deliverer";
}

void DropHostAppEvent(void* data) {
  auto* entry = static_cast<HostAppEvent*>(data);
  delete entry;
}

// The one runtime of the process, while it is up: Start sets it, Stop clears
// it, and the callbacks that carry only a word of data find it here (1601).
Runtime* g_runtime = nullptr;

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
Runtime* Runtime::Get() {
  return g_runtime;
}

Runtime::Runtime(Site* site,
                 const GURL& entry,
                 std::vector<std::string> arg_li,
                 DoneCallback on_done,
                 bool test,
                 HostServices services)
    : site_(site),
      entry_(entry),
      on_done_(std::move(on_done)),
      test_(test),
      arg_li_(std::move(arg_li)),
      services_(std::move(services)) {}

Runtime::~Runtime() {
  // On the host thread, after its message loop has ended (HostThread owns
  // this runtime and lets it go in CleanUp).
  holder_.reset();
}

void Runtime::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  // The plugins of the script make resources, and a wrapper of a resource is
  // an object of the cpp heap of its isolate (0304): the isolate of the script
  // carries one, as the isolate of a page does. The process initialized cppgc
  // with V8, before the renderer of the host came up.
  std::unique_ptr<v8::CppHeap> cpp_heap =
      v8::CppHeap::Create(gin::V8Platform::Get(), v8::CppHeapCreateParams({}));
  holder_ = std::make_unique<gin::IsolateHolder>(
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      gin::IsolateHolder::AccessMode::kSingleThread,
      gin::IsolateHolder::AllowAtomicsWaitMode::kDisallowAtomicsWait,
      gin::IsolateHolder::IsolateType::kUtility,
      gin::IsolateHolder::IsolateCreationMode::kNormal,
      /*create_histogram_callback=*/nullptr,
      /*add_histogram_sample_callback=*/nullptr,
      /*user_visible_task_runner=*/nullptr,
      /*best_effort_task_runner=*/nullptr, std::move(cpp_heap));
  isolate_ = holder_->isolate();
  isolate_atomic_.store(isolate_);
  v8::Isolate::Scope isolate_scope(isolate_);
  if (terminate_requested_.load()) {
    isolate_->TerminateExecution();
  }
  isolate_->SetMicrotasksPolicy(v8::MicrotasksPolicy::kAuto);
  isolate_->SetHostImportModuleDynamicallyCallback(&ModuleLoader::Import);
  isolate_->SetHostInitializeImportMetaObjectCallback(&Runtime::InitImportMeta);
  // The rejections that nobody hears are held here, and a task of the
  // runtime that ends reports the ones still unhandled as `error` events
  // (1604).
  isolate_->SetPromiseRejectCallback(&Runtime::OnPromiseReject);

  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = v8::Context::New(isolate_);
  if (context.IsEmpty()) {
    Done(false, "no context for the startup script");
    return;
  }
  context_.Reset(isolate_, context);
  loader_ = std::make_unique<ModuleLoader>(isolate_, context, site_, this);
  // The one context of the plugin side of the script: the caller of the
  // service for every window call of the script, the receiver of the app
  // messages, and the source of `web0:window` and of the plugin modules
  // (1302, 1303, 1603, 1609).
  plugin_context_ = std::make_unique<PluginContext>(
      isolate_, context, url::Origin::Create(GURL(kAppUrl)),
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      web0::CallerKind::kHost, 0, 0);
  {
    v8::Context::Scope context_scope(context);
    Install(context);
  }
  // The app events of 1604 go through one sink on this thread, whose
  // deliverer enters the isolate for every callback. Set before the entry
  // runs, so the script subscribes from the start.
  AppEventSink sink;
  sink.runner = base::SingleThreadTaskRunner::GetCurrentDefault();
  sink.alive = alive_;
  sink.dispatch = this;
  sink.deliver = &Runtime::DeliverAppEvent;
  AppEvents::Get().SetSink(std::move(sink));
  g_runtime = this;
  RunEntry();
  // A promise resolved from C++ (the entry of a script without a top-level
  // await) has its microtasks queued but no JavaScript call to unwind. Run
  // them once, outside the TryCatch of the entry, unless the script was
  // stopped.
  if (!isolate_->IsExecutionTerminating()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
  // The entry is done; a rejection it left unhandled goes out here (1604).
  FlushUnhandled();
}

void Runtime::Stop() {
  if (!started_) {
    return;
  }
  {
    v8::Isolate::Scope isolate_scope(isolate_);
    v8::HandleScope handle_scope(isolate_);
    if (isolate_->IsExecutionTerminating()) {
      isolate_->CancelTerminateExecution();
    }
    timeout_timer_li_.clear();
    interval_timer_li_.clear();
    timeout_li_.clear();
    interval_li_.clear();
    plugin_li_.clear();
    // The app events of the script end with the runtime: the hub drops every
    // subscription of it, on this thread, before the functions go (1604).
    reject_li_.clear();
    alive_->store(false, std::memory_order_release);
    AppEvents::Get().ClearSink();
    // The plugin side of the context goes before the modules: the plugins
    // hear the end of the context, and the service forgets its caller and
    // cancels the window calls and the messages of the script, on this thread
    // (1302, 1303, 1609).
    plugin_context_.reset();
    plugin_allow_li_.clear();
    plugin_wait_li_.clear();
    if (loader_) {
      loader_->Reset();
      loader_.reset();
    }
    context_.Reset();
  }
  g_runtime = nullptr;
  // The isolate itself stays with holder_, which the destructor of this
  // Runtime lets go on the host thread after its loop ended. Stop only clears
  // the references and the pointers that name it: Terminate is forbidden once
  // this returned.
  isolate_atomic_.store(nullptr);
  isolate_ = nullptr;
  started_ = false;
}

void Runtime::Terminate() {
  terminate_requested_.store(true);
  v8::Isolate* isolate = isolate_atomic_.load();
  if (isolate) {
    isolate->TerminateExecution();
  }
}

v8::Local<v8::Function> Runtime::MakeFunction(
    v8::Local<v8::Context> context,
    v8::FunctionCallback callback) {
  return v8::Function::New(
             context, callback,
             v8::External::New(isolate_, this,
                               v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
}

void Runtime::Install(v8::Local<v8::Context> context) {
  v8::Local<v8::Object> global = context->Global();
  const auto set = [&](v8::Local<v8::Object> object, const char* name,
                       v8::FunctionCallback callback) {
    object->Set(context, StringOf(isolate_, name),
                MakeFunction(context, callback))
        .Check();
  };
  set(global, "setTimeout", &Runtime::SetTimeout);
  set(global, "setInterval", &Runtime::SetInterval);
  set(global, "clearTimeout", &Runtime::ClearTimeout);
  set(global, "clearInterval", &Runtime::ClearInterval);
  set(global, "queueMicrotask", &Runtime::QueueMicrotask);

  v8::Local<v8::Object> console = v8::Object::New(isolate_);
  set(console, "log", &Runtime::ConsoleInfo);
  set(console, "info", &Runtime::ConsoleInfo);
  set(console, "warn", &Runtime::ConsoleWarn);
  set(console, "error", &Runtime::ConsoleError);
  global->Set(context, StringOf(isolate_, "console"), console).Check();
}

void Runtime::RunEntry() {
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::TryCatch try_catch(isolate_);

  v8::Local<v8::Module> module;
  if (!loader_->Load(entry_).ToLocal(&module)) {
    Done(false, Report(try_catch, context));
    return;
  }
  if (module->InstantiateModule(context, &ModuleLoader::Resolve).IsNothing()) {
    Done(false, Report(try_catch, context));
    return;
  }
  v8::Local<v8::Promise> promise;
  if (!loader_->Evaluate(module).ToLocal(&promise)) {
    Done(false, Report(try_catch, context));
    return;
  }
  v8::Local<v8::Function> on_ok =
      v8::Function::New(
          context,
          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            Self(info)->Done(true, std::string());
          },
          v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
          .ToLocalChecked();
  v8::Local<v8::Function> on_err =
      v8::Function::New(
          context,
          [](const v8::FunctionCallbackInfo<v8::Value>& info) {
            Runtime* self = Self(info);
            v8::Local<v8::Context> context =
                self->isolate_->GetCurrentContext();
            self->Done(false, Describe(self->isolate_, context, info[0]));
          },
          v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
          .ToLocalChecked();
  if (promise->Then(context, on_ok, on_err).IsEmpty()) {
    Done(false, "the entry could not be awaited");
  }
}

void Runtime::Done(bool ok, std::string error) {
  if (done_ || terminate_requested_.load()) {
    return;
  }
  done_ = true;
  if (!ok && !error.empty()) {
    Say(error, false, true);
  }
  if (on_done_) {
    std::move(on_done_).Run(ok, std::move(error));
  }
}

void Runtime::Say(const std::string& text, bool warning, bool error) {
  if (test_) {
    fprintf(stdout, "host: %s\n", text.c_str());
    fflush(stdout);
  } else if (error) {
    LOG(ERROR) << "host: " << text;
  } else if (warning) {
    LOG(WARNING) << "host: " << text;
  } else {
    LOG(INFO) << "host: " << text;
  }
}

std::string Runtime::Report(v8::TryCatch& try_catch,
                            v8::Local<v8::Context> context) {
  if (try_catch.HasTerminated()) {
    return "the startup script was stopped";
  }
  v8::Local<v8::Value> error = try_catch.Exception();
  if (error.IsEmpty()) {
    return "the startup script failed";
  }
  std::string text = Describe(isolate_, context, error);
  return text.empty() ? "the startup script failed" : text;
}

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
  }
  entry->fn.Get(isolate)
      ->Call(context, v8::Undefined(isolate), argc, arg_li)
      .IsEmpty();
  if (try_catch.HasCaught()) {
    if (payload.kind == AppEventKind::kError) {
      // An error event that throws reports no second error: the log has it.
      LOG(WARNING) << "web0: the error callback of the startup script threw";
    } else {
      // What an app event callback let escape is an uncaught error like any
      // other (1604).
      self->ReportError(
          ErrorPayloadOf(isolate, context, try_catch.Exception()));
    }
    try_catch.Reset();
  }
  AfterTask(isolate);
}

// static
AppEventPayload Runtime::ErrorPayloadOf(v8::Isolate* isolate,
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
    // What a timer let escape is an uncaught error (1604): the `error`
    // subscribers hear it, or the log has it as before.
    ReportError(ErrorPayloadOf(isolate_, context, try_catch.Exception()));
    try_catch.Reset();
  }
  // The task is over: a rejection that stayed unhandled goes out now (1604).
  FlushUnhandled();
}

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
  Call call;
  call.fn.Reset(isolate_, info[0].As<v8::Function>());
  for (int i = 2; i < info.Length(); ++i) {
    call.arg_li.emplace_back(isolate_, info[i]);
  }
  if (interval) {
    interval_li_.emplace(id, std::move(call));
    auto timer = std::make_unique<base::RepeatingTimer>();
    timer->Start(FROM_HERE, base::Milliseconds(delay),
                 base::BindRepeating(&Runtime::FireInterval,
                                     base::Unretained(this), id));
    interval_timer_li_.emplace(id, std::move(timer));
  } else {
    timeout_li_.emplace(id, std::move(call));
    auto timer = std::make_unique<base::OneShotTimer>();
    timer->Start(
        FROM_HERE, base::Milliseconds(delay),
        base::BindOnce(&Runtime::FireTimeout, base::Unretained(this), id));
    timeout_timer_li_.emplace(id, std::move(timer));
  }
  info.GetReturnValue().Set(id);
  return id;
}

void Runtime::FireTimeout(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  timeout_timer_li_.erase(id);
  auto node = timeout_li_.extract(id);
  if (node.empty()) {
    return;
  }
  Call call = std::move(node.mapped());
  CallWith(call);
}

void Runtime::FireInterval(int id) {
  v8::Isolate::Scope isolate_scope(isolate_);
  auto at = interval_li_.find(id);
  if (at == interval_li_.end()) {
    return;
  }
  at->second.firing = true;
  CallWith(at->second);
  at->second.firing = false;
  if (at->second.cleared) {
    interval_li_.erase(at);
  }
}

void Runtime::ClearTimer(int id, bool interval) {
  if (interval) {
    interval_timer_li_.erase(id);
    auto at = interval_li_.find(id);
    if (at == interval_li_.end()) {
      return;
    }
    if (at->second.firing) {
      // The callback is on the stack: let it finish first.
      at->second.cleared = true;
    } else {
      interval_li_.erase(at);
    }
  } else {
    timeout_timer_li_.erase(id);
    timeout_li_.erase(id);
  }
}

Runtime* Runtime::Self(const v8::FunctionCallbackInfo<v8::Value>& info) {
  return static_cast<Runtime*>(info.Data().As<v8::External>()->Value(
      v8::kExternalPointerTypeTagDefault));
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

v8::Local<v8::Array> Runtime::MakeArgLi(v8::Local<v8::Context> context) {
  v8::Local<v8::Array> array = v8::Array::New(isolate_, arg_li_.size());
  for (size_t at = 0; at < arg_li_.size(); ++at) {
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate_, arg_li_[at].data(),
                                 v8::NewStringType::kNormal,
                                 arg_li_[at].size())
             .ToLocal(&text)) {
      return array;
    }
    array->Set(context, static_cast<uint32_t>(at), text).Check();
  }
  array->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return array;
}

v8::MaybeLocal<v8::Value> Runtime::AppExportOf(
    std::string_view name,
    v8::Local<v8::Context> context) {
  // The exports of `web0:app` the host answers (1603): a call of the
  // application, the frozen list of the arguments, or a constant of the
  // client. The window module and the plugins never come through here.
  enum class Value { kNone, kArgLi, kAppDir, kExeDir, kVersion };
  struct Entry {
    std::string_view name;
    v8::FunctionCallback fn;
    Value value;
  };
  static constexpr Entry kEntryLi[] = {
      {"name", &Runtime::AppName, Value::kNone},
      {"loadPlugin", &Runtime::AppLoadPlugin, Value::kNone},
      // The lifecycle of the application (1604): keep-alive, exit and the app
      // events, the main script alone.
      {"allow", &Runtime::AppAllow, Value::kNone},
      {"keepAlive", &Runtime::AppKeepAlive, Value::kNone},
      {"exit", &Runtime::AppExit, Value::kNone},
      {"on", &Runtime::AppOn, Value::kNone},
      {"off", &Runtime::AppOff, Value::kNone},
      {"arg_li", nullptr, Value::kArgLi},
      {"app_dir", nullptr, Value::kAppDir},
      {"exe_dir", nullptr, Value::kExeDir},
      {"version", nullptr, Value::kVersion},
  };
  for (const Entry& entry : kEntryLi) {
    if (entry.name != name) {
      continue;
    }
    if (entry.fn) {
      return MakeFunction(context, entry.fn);
    }
    switch (entry.value) {
      case Value::kArgLi:
        return MakeArgLi(context);
      case Value::kAppDir:
        return StringOf(isolate_, AppDir());
      case Value::kExeDir:
        return StringOf(isolate_, ExeDir());
      case Value::kVersion:
        return StringOf(isolate_, ClientVersion());
      case Value::kNone:
        break;
    }
  }
  ThrowError(isolate_, kNoSuchExport);
  return v8::MaybeLocal<v8::Value>();
}

Runtime::PluginState Runtime::PluginStateOf(std::string_view name) const {
  // A load on its way makes every plugin module wait: the table it appends to
  // is the one a bind would read (1609).
  if (!plugin_wait_li_.empty()) {
    return PluginState::kLoading;
  }
  return plugin_allow_li_.contains(name) ? PluginState::kLoaded
                                         : PluginState::kNone;
}

// static
void Runtime::AppName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    ThrowType(isolate, "name takes a string");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, isolate->GetCurrentContext(), "StateError",
               "the first window is there");
    return;
  }
  const std::string name = TextOf(isolate, info[0]);
  SetClientName(name);
  self->services_.update_name.Run(name);
}

// static
void Runtime::AppLoadPlugin(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsArray()) {
    ThrowType(isolate, "loadPlugin takes an array of names");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, context, "StateError",
             "the first window is there");
    return;
  }
  // The table of the plugins does not move once a module bound a function of
  // it (1609): a load now would leave the functions that are there naming a
  // table that moved.
  if (self->plugin_context_->has_bound_module()) {
    ThrowNamed(isolate, context, "StateError",
               "a plugin module is imported already");
    return;
  }
  v8::Local<v8::Array> ask = info[0].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      ThrowType(isolate, "a plugin name is a string");
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  // The load is one call of the script, with a word of its own: no table of the
  // process hands it out.
  const uint64_t load_id = AllocId(IdKind::kCall);
  self->plugin_li_.emplace(load_id,
                           v8::Global<v8::Object>(isolate, resolver));
  // No module of these names is importable until the load came back: a table
  // that is still growing is no table to bind (1609).
  for (const std::string& name : name_li) {
    ++self->plugin_wait_li_[name];
  }
  std::vector<std::string> wait_li = name_li;
  self->services_.load_plugin.Run(
      name_li,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::PluginsLoaded, base::Unretained(self),
                         load_id, std::move(wait_li))));
  info.GetReturnValue().Set(promise);
}

// static
void Runtime::AppAllow(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsArray()) {
    ThrowType(isolate, "allow takes an origin and an array of names");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, context, "StateError",
             "the first window is there");
    return;
  }
  const std::string origin = TextOf(isolate, info[0]);
  v8::Local<v8::Array> ask = info[1].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      ThrowType(isolate, "a name of allow is a string");
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  std::string error;
  if (!AddPolicyRule(origin, name_li, &error)) {
    ThrowError(isolate, error);
  }
}

// static
void Runtime::AppKeepAlive(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  bool on = false;
  if (info.Length() < 1 || !info[0]->IsBoolean()) {
    ThrowType(isolate, "keepAlive takes a boolean");
    return;
  }
  on = info[0]->BooleanValue(isolate);
  if (self->terminate_requested_.load() || !self->services_.keep_alive) {
    return;
  }
  // The keep-alive lives on the UI thread: a source is one call there,
  // whatever the windows are (1604).
  self->services_.keep_alive.Run(on);
}

// static
void Runtime::AppExit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  int32_t code = 0;
  if (info.Length() > 0 && !info[0]->Int32Value(context).To(&code)) {
    // `valueOf` threw: the exception is the answer.
    return;
  }
  if (self->terminate_requested_.load() || !self->services_.exit_app) {
    return;
  }
  // The exit skips `before_quit`, and the code is the one the script gave
  // (1604).
  self->services_.exit_app.Run(code);
}

// static
void Runtime::AppOn(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[1]->IsFunction()) {
    ThrowType(isolate, "on takes the names of the events and a function");
    return;
  }
  // One name, or an array of them, as the `on` of `web0:window` takes the
  // kinds (1303). The vocabulary is closed: an unknown name is a TypeError,
  // never a subscription to nothing (1604).
  uint32_t mask = 0;
  bool names_ok = info[0]->IsString();
  if (names_ok) {
    const std::optional<AppEventKind> kind =
        AppEventOfName(TextOf(isolate, info[0]));
    if (!kind) {
      names_ok = false;
    } else {
      mask = AppEventBit(*kind);
    }
  } else if (info[0]->IsArray()) {
    names_ok = true;
    v8::Local<v8::Array> name_li = info[0].As<v8::Array>();
    for (uint32_t at = 0; at < name_li->Length() && names_ok; ++at) {
      v8::Local<v8::Value> name;
      if (!name_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
        names_ok = false;
        break;
      }
      const std::optional<AppEventKind> kind = AppEventOfName(TextOf(isolate, name));
      if (!kind) {
        names_ok = false;
        break;
      }
      mask |= AppEventBit(*kind);
    }
  }
  if (!names_ok) {
    ThrowType(isolate, "on takes the names of the app events and a function");
    return;
  }
  // An empty list names no event: the subscription would watch nothing, and
  // the script would hear of it as a hub that is gone (1604).
  if (mask == 0) {
    ThrowType(isolate, "on takes at least one app event");
    return;
  }
  auto* event = new HostAppEvent();
  event->fn.Reset(isolate, info[1].As<v8::Function>());
  AppEventCallback callback;
  callback.data = event;
  callback.call = &HostAppEventMarker;
  callback.drop = &DropHostAppEvent;
  const uint64_t subscription = AppEvents::Get().Subscribe(mask, callback);
  if (subscription == 0) {
    event->fn.Reset();
    delete event;
    ThrowError(isolate, kScriptGone);
    return;
  }
  info.GetReturnValue().Set(
      v8::Number::New(isolate, static_cast<double>(IdNumber(subscription))));
}

// static
void Runtime::AppOff(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  uint64_t subscription = 0;
  if (info.Length() < 1 ||
      !web0::SafeSubscriptionId(isolate, info[0], &subscription)) {
    return;
  }
  AppEvents::Get().Unsubscribe(IdOf(IdKind::kAppEvent, subscription));
  info.GetReturnValue().Set(v8::Undefined(isolate));
}

// static
void Runtime::AppNewWindowAnswer(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  Runtime* self = Get();
  if (!self || request == 0) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  WindowOp ask;
  bool open = false;
  if (info.Length() > 0 && !info[0]->IsNull() && !info[0]->IsUndefined()) {
    // The options of `open`, read here where the isolate is: the UI thread
    // takes the ask as it is (1604). A bad option is a TypeError of the
    // script, and the ask stays pending for its deadline.
    WindowOp seed;
    seed.cap = AppPageCap();
    seed.caller_cap = AllCap();
    seed.caller_is_host = true;
    std::string error;
    if (!ReadWindowOp(isolate, context, info[0], &seed, &ask, &error)) {
      RefuseIfNoPending(isolate, error);
      return;
    }
    open = true;
  }
  if (self->terminate_requested_.load() || !self->services_.new_window_answer) {
    return;
  }
  // The verdict lands on the ask before the UI thread hears of it: an
  // accepted ask is the one that makes a window, a refused one is a no, and
  // the first verdict wins over the deadline (1604).
  AppEvents::Get().AnswerAsk(request, open);
  self->services_.new_window_answer.Run(request, open, std::move(ask));
}

// static
void Runtime::AppPreventQuit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  if (request != 0) {
    AppEvents::Get().AnswerAsk(request, false);
  }
}

void Runtime::PluginsLoaded(uint64_t load_id,
                            const std::vector<std::string>& name_li,
                            PluginLoadResult result) {
  // The names are on their way no more: the modules of the ones that loaded
  // are importable from here (1609).
  for (const std::string& name : name_li) {
    const auto at = plugin_wait_li_.find(name);
    if (at == plugin_wait_li_.end()) {
      continue;
    }
    if (--at->second == 0) {
      plugin_wait_li_.erase(at);
    }
    if (result.error.empty()) {
      plugin_allow_li_.insert(name);
    }
  }
  SettlePromise(plugin_li_, load_id, result.error,
                [](v8::Isolate* isolate, v8::Local<v8::Context>) {
                  return v8::Undefined(isolate);
                });
}

void Runtime::SettlePromise(
    std::map<uint64_t, v8::Global<v8::Object>>& promise_li,
    uint64_t id,
    std::string_view error,
    base::FunctionRef<v8::Local<v8::Value>(v8::Isolate*,
                                          v8::Local<v8::Context>)> value_of) {
  const auto at = promise_li.find(id);
  if (at == promise_li.end() || !isolate_) {
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Promise::Resolver> resolver =
      v8::Local<v8::Promise::Resolver>::Cast(at->second.Get(isolate_));
  if (error.empty()) {
    resolver->Resolve(context, value_of(isolate_, context)).Check();
  } else {
    resolver->Reject(context, ErrorOf(isolate_, error)).Check();
  }
  promise_li.erase(at);
  if (!terminate_requested_.load()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
  FlushUnhandled();
}

void Runtime::InitImportMeta(v8::Local<v8::Context> context,
                             v8::Local<v8::Module> module,
                             v8::Local<v8::Object> meta) {
  meta->Set(context, StringOf(v8::Isolate::GetCurrent(), "url"),
            module->GetResourceName())
      .Check();
}

}  // namespace web0::host
