#include "web0/client/host/runtime.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-message.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/host/module_loader.h"
#include "web0/client/site.h"

namespace web0::host {

namespace {

// The text of a V8 value, empty where it is not a string.
std::string TextOf(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value text(isolate, value);
  return *text ? std::string(*text, text.length()) : std::string();
}

// The text of the arguments of console.log, as one line.
std::string TextOf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  std::string text;
  for (int i = 0; i < info.Length(); ++i) {
    if (i != 0) {
      text += ' ';
    }
    text += TextOf(isolate, info[i]);
  }
  return text;
}

// A V8 string of a C string.
v8::Local<v8::String> StringOf(v8::Isolate* isolate, const char* text) {
  return v8::String::NewFromUtf8(isolate, text, v8::NewStringType::kNormal)
      .ToLocalChecked();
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

}  // namespace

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
  holder_ = std::make_unique<gin::IsolateHolder>(
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      gin::IsolateHolder::AccessMode::kSingleThread,
      gin::IsolateHolder::AllowAtomicsWaitMode::kDisallowAtomicsWait,
      gin::IsolateHolder::IsolateType::kUtility);
  isolate_ = holder_->isolate();
  isolate_atomic_.store(isolate_);
  v8::Isolate::Scope isolate_scope(isolate_);
  if (terminate_requested_.load()) {
    isolate_->TerminateExecution();
  }
  isolate_->SetMicrotasksPolicy(v8::MicrotasksPolicy::kAuto);
  isolate_->SetHostImportModuleDynamicallyCallback(&ModuleLoader::Import);
  isolate_->SetHostInitializeImportMetaObjectCallback(&Runtime::InitImportMeta);

  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = v8::Context::New(isolate_);
  if (context.IsEmpty()) {
    Done(false, "no context for the startup script");
    return;
  }
  // Slot 0 belongs to the debugger in V8 and gin; slot 1 is the module
  // loader's.
  constexpr int kRuntimeSlot = 2;
  context->SetAlignedPointerInEmbedderDataV2(kRuntimeSlot, this,
                                             v8::kEmbedderDataTypeTagDefault);
  context_.Reset(isolate_, context);
  loader_ = std::make_unique<ModuleLoader>(isolate_, context, site_, this);
  {
    v8::Context::Scope context_scope(context);
    Install(context);
  }
  RunEntry();
  // A promise resolved from C++ (the entry of a script without a top-level
  // await) has its microtasks queued but no JavaScript call to unwind. Run
  // them once, outside the TryCatch of the entry, unless the script was
  // stopped.
  if (!isolate_->IsExecutionTerminating()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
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
    open_li_.clear();
    plugin_li_.clear();
    if (loader_) {
      loader_->Reset();
      loader_.reset();
    }
    context_.Reset();
  }
  // The isolate goes after the scopes that enter it, and no thread may
  // terminate it from here on. The holder itself goes with this Runtime, on
  // the host thread after its loop has ended, so no V8 foreground task is
  // left running against a disposed isolate.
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

void Runtime::Install(v8::Local<v8::Context> context) {
  v8::Local<v8::Object> global = context->Global();
  const auto set = [&](const char* name, v8::FunctionCallback callback) {
    v8::Local<v8::Function> fn =
        v8::Function::New(context, callback,
                          v8::External::New(isolate_, this,
                                            v8::kExternalPointerTypeTagDefault))
            .ToLocalChecked();
    global->Set(context, StringOf(isolate_, name), fn).Check();
  };
  set("setTimeout", &Runtime::SetTimeout);
  set("setInterval", &Runtime::SetInterval);
  set("clearTimeout", &Runtime::ClearTimeout);
  set("clearInterval", &Runtime::ClearInterval);
  set("queueMicrotask", &Runtime::QueueMicrotask);

  v8::Local<v8::Object> console = v8::Object::New(isolate_);
  const auto set_console = [&](const char* name,
                               v8::FunctionCallback callback) {
    v8::Local<v8::Function> fn =
        v8::Function::New(context, callback,
                          v8::External::New(isolate_, this,
                                            v8::kExternalPointerTypeTagDefault))
            .ToLocalChecked();
    console->Set(context, StringOf(isolate_, name), fn).Check();
  };
  set_console("log", &Runtime::ConsoleInfo);
  set_console("info", &Runtime::ConsoleInfo);
  set_console("warn", &Runtime::ConsoleWarn);
  set_console("error", &Runtime::ConsoleError);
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
  if (!module->Evaluate(context).ToLocal(&promise)) {
    Done(false, Report(try_catch, context));
    return;
  }
  if (promise->State() == v8::Promise::kFulfilled) {
    Done(true, std::string());
    return;
  }
  if (promise->State() == v8::Promise::kRejected) {
    Done(false, TextOf(isolate_, promise->Result()));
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
    Say(Report(try_catch, context), false, true);
  }
}

int Runtime::AddTimer(const v8::FunctionCallbackInfo<v8::Value>& info,
                      bool interval) {
  if (isolate_->IsExecutionTerminating()) {
    return 0;
  }
  v8::Local<v8::Context> context = isolate_->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsFunction()) {
    isolate_->ThrowException(v8::Exception::TypeError(
        StringOf(isolate_, "wants a function as the first argument")));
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
    self->isolate_->ThrowException(
        v8::Exception::TypeError(StringOf(self->isolate_, "wants a function")));
    return;
  }
  self->isolate_->GetCurrentContext()->GetMicrotaskQueue()->EnqueueMicrotask(
      self->isolate_, info[0].As<v8::Function>());
}

v8::Local<v8::Function> Runtime::MakeWindowOpen(
    v8::Local<v8::Context> context) {
  return v8::Function::New(
             context, &Runtime::WindowOpen,
             v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
}

void Runtime::WindowOpen(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (!self->services_.open_window) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, "the platform has no windows")));
    return;
  }
  if (info.Length() < 1 || !info[0]->IsObject()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "open takes an object")));
    return;
  }
  v8::Local<v8::Object> options = info[0].As<v8::Object>();
  v8::Local<v8::Value> url;
  if (!options->Get(context, StringOf(isolate, "url")).ToLocal(&url) ||
      !url->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "open wants a url of the page")));
    return;
  }
  OpenWindowOptions ask;
  ask.url = TextOf(isolate, url);
  // The startup script is the host: it holds every capability, and no
  // capability of the window is beyond its range (1602).
  ask.caller_is_host = true;
  ask.caller_cap = AllCap();

  // A side or a switch the script leaves out is the default of the client.
  const auto number = [&](const char* name, int* out) {
    v8::Local<v8::Value> value;
    if (!options->Get(context, StringOf(isolate, name)).ToLocal(&value)) {
      return false;
    }
    if (value->IsUndefined() || value->IsNull()) {
      return true;
    }
    int32_t parsed = 0;
    if (!value->Int32Value(context).To(&parsed)) {
      return false;
    }
    *out = parsed;
    return true;
  };
  const auto flag = [&](const char* name, std::optional<bool>* out) {
    v8::Local<v8::Value> value;
    if (!options->Get(context, StringOf(isolate, name)).ToLocal(&value)) {
      return false;
    }
    if (value->IsUndefined() || value->IsNull()) {
      return true;
    }
    if (!value->IsBoolean()) {
      return false;
    }
    *out = value->BooleanValue(isolate);
    return true;
  };
  int width = 0;
  int height = 0;
  if (!number("width", &width) || !number("height", &height)) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "width and height are numbers")));
    return;
  }
  if (width != 0 || height != 0) {
    ask.size = gfx::Size(width, height);
  }
  if (!flag("frameless", &ask.frameless) ||
      !flag("transparent", &ask.transparent) ||
      !flag("on_top", &ask.on_top) ||
      !flag("fullscreen", &ask.fullscreen)) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "a window switch is a boolean")));
    return;
  }
  // The kind of the window: an application window unless the script says
  // `trust: 'web'` (1602).
  v8::Local<v8::Value> trust;
  if (!options->Get(context, StringOf(isolate, "trust")).ToLocal(&trust)) {
    return;
  }
  if (!trust->IsUndefined() && !trust->IsNull()) {
    if (!trust->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "trust is 'app' or 'web'")));
      return;
    }
    const std::string name = TextOf(isolate, trust);
    if (name == "app") {
      ask.trust = WindowTrust::kApp;
    } else if (name == "web") {
      ask.trust = WindowTrust::kWeb;
    } else {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "trust is 'app' or 'web'")));
      return;
    }
  }
  // Where a top level navigation that leaves the trusted origins goes.
  v8::Local<v8::Value> nav;
  if (!options->Get(context, StringOf(isolate, "nav")).ToLocal(&nav)) {
    return;
  }
  if (!nav->IsUndefined() && !nav->IsNull()) {
    if (!nav->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "nav is 'external', 'deny' or 'allow'")));
      return;
    }
    const std::string name = TextOf(isolate, nav);
    if (name == "external") {
      ask.nav = NavPolicy::kExternal;
    } else if (name == "deny") {
      ask.nav = NavPolicy::kDeny;
    } else if (name == "allow") {
      ask.nav = NavPolicy::kAllow;
    } else {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "nav is 'external', 'deny' or 'allow'")));
      return;
    }
  }
  // The capabilities of the window, where the script grants a set of its own.
  v8::Local<v8::Value> cap;
  if (!options->Get(context, StringOf(isolate, "cap_li")).ToLocal(&cap)) {
    return;
  }
  if (!cap->IsUndefined() && !cap->IsNull()) {
    if (!cap->IsArray()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "cap_li is an array of capability names")));
      return;
    }
    v8::Local<v8::Array> cap_li = cap.As<v8::Array>();
    std::vector<std::string> name_li;
    name_li.reserve(cap_li->Length());
    for (uint32_t at = 0; at < cap_li->Length(); ++at) {
      v8::Local<v8::Value> name;
      if (!cap_li->Get(context, at).ToLocal(&name)) {
        return;
      }
      if (!name->IsString()) {
        isolate->ThrowException(v8::Exception::TypeError(
            StringOf(isolate, "cap_li is an array of capability names")));
        return;
      }
      name_li.push_back(TextOf(isolate, name));
    }
    ask.cap_li = std::move(name_li);
  }
  if (self->terminate_requested_.load()) {
    return;
  }

  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  const int open_id = self->next_open_++;
  self->open_li_.emplace(open_id, v8::Global<v8::Object>(isolate, resolver));
  self->services_.open_window.Run(
      ask,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::Opened, base::Unretained(self), open_id)));
  info.GetReturnValue().Set(promise);
}

v8::Local<v8::Function> Runtime::MakeAppName(
    v8::Local<v8::Context> context) {
  return v8::Function::New(
             context, &Runtime::AppName,
             v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
}

v8::Local<v8::Function> Runtime::MakeAppLoadPlugin(
    v8::Local<v8::Context> context) {
  return v8::Function::New(
             context, &Runtime::AppLoadPlugin,
             v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
}

v8::Local<v8::Function> Runtime::MakeAppAllow(
    v8::Local<v8::Context> context) {
  return v8::Function::New(
             context, &Runtime::AppAllow,
             v8::External::New(isolate_, this, v8::kExternalPointerTypeTagDefault))
      .ToLocalChecked();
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

v8::MaybeLocal<v8::Value> Runtime::MakeBuiltinExport(
    std::string_view module,
    std::string_view name,
    v8::Local<v8::Context> context) {
  if (module == "window" && name == "open") {
    return MakeWindowOpen(context);
  }
  if (module == "app") {
    if (name == "name") {
      return MakeAppName(context);
    }
    if (name == "loadPlugin") {
      return MakeAppLoadPlugin(context);
    }
    if (name == "allow") {
      return MakeAppAllow(context);
    }
    if (name == "arg_li") {
      return MakeArgLi(context);
    }
    // The read-only constants of the client (1603).
    std::string text;
    if (name == "app_dir") {
      text = AppDir();
    } else if (name == "exe_dir") {
      text = ExeDir();
    } else if (name == "version") {
      text = ClientVersion();
    } else {
      isolate_->ThrowException(v8::Exception::Error(
          StringOf(isolate_, "the module of the client has no such export")));
      return v8::MaybeLocal<v8::Value>();
    }
    v8::Local<v8::String> value;
    if (!v8::String::NewFromUtf8(isolate_, text.data(),
                                 v8::NewStringType::kNormal, text.size())
             .ToLocal(&value)) {
      return v8::MaybeLocal<v8::Value>();
    }
    return value;
  }
  isolate_->ThrowException(v8::Exception::Error(
      StringOf(isolate_, "the module of the client has no such export")));
  return v8::MaybeLocal<v8::Value>();
}

// static
void Runtime::AppName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "name takes a string")));
    return;
  }
  if (HasWindow()) {
    v8::Local<v8::Context> context = isolate->GetCurrentContext();
    v8::Local<v8::Value> error =
        v8::Exception::Error(StringOf(isolate, "the first window is there"));
    error.As<v8::Object>()
        ->Set(context, StringOf(isolate, "name"),
              StringOf(isolate, "StateError"))
        .Check();
    isolate->ThrowException(error);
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
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "loadPlugin takes an array of names")));
    return;
  }
  if (HasWindow()) {
    v8::Local<v8::Value> error =
        v8::Exception::Error(StringOf(isolate, "the first window is there"));
    error.As<v8::Object>()
        ->Set(context, StringOf(isolate, "name"),
              StringOf(isolate, "StateError"))
        .Check();
    isolate->ThrowException(error);
    return;
  }
  v8::Local<v8::Array> ask = info[0].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "a plugin name is a string")));
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  const int load_id = self->next_plugin_load_++;
  self->plugin_li_.emplace(load_id,
                           v8::Global<v8::Object>(isolate, resolver));
  self->services_.load_plugin.Run(
      name_li,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::PluginsLoaded, base::Unretained(self),
                         load_id)));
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
    isolate->ThrowException(v8::Exception::TypeError(
        StringOf(isolate, "allow takes an origin and an array of names")));
    return;
  }
  if (HasWindow()) {
    v8::Local<v8::Value> error =
        v8::Exception::Error(StringOf(isolate, "the first window is there"));
    error.As<v8::Object>()
        ->Set(context, StringOf(isolate, "name"),
              StringOf(isolate, "StateError"))
        .Check();
    isolate->ThrowException(error);
    return;
  }
  const std::string origin = TextOf(isolate, info[0]);
  v8::Local<v8::Array> ask = info[1].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      isolate->ThrowException(v8::Exception::TypeError(
          StringOf(isolate, "a name of allow is a string")));
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  std::string error;
  if (!AddPolicyRule(origin, name_li, &error)) {
    isolate->ThrowException(
        v8::Exception::Error(StringOf(isolate, error.c_str())));
  }
}

void Runtime::PluginsLoaded(int load_id, PluginLoadResult result) {
  const auto at = plugin_li_.find(load_id);
  if (at == plugin_li_.end() || !isolate_) {
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Object> object = at->second.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver =
      v8::Local<v8::Promise::Resolver>::Cast(object);
  if (!result.error.empty()) {
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate_, result.error.data(),
                                 v8::NewStringType::kNormal,
                                 result.error.size())
             .ToLocal(&text)) {
      return;
    }
    resolver->Reject(context, v8::Exception::Error(text)).Check();
  } else {
    resolver->Resolve(context, v8::Undefined(isolate_)).Check();
  }
  plugin_li_.erase(at);
  if (!terminate_requested_.load()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
}

void Runtime::Opened(int open_id, OpenWindowResult result) {
  const auto at = open_li_.find(open_id);
  if (at == open_li_.end() || !isolate_) {
    return;
  }
  v8::Isolate::Scope isolate_scope(isolate_);
  v8::HandleScope handle_scope(isolate_);
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Object> object = at->second.Get(isolate_);
  v8::Local<v8::Promise::Resolver> resolver =
      v8::Local<v8::Promise::Resolver>::Cast(object);
  if (!result.error.empty()) {
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate_, result.error.data(),
                                 v8::NewStringType::kNormal,
                                 result.error.size())
             .ToLocal(&text)) {
      return;
    }
    resolver->Reject(context, v8::Exception::Error(text)).Check();
  } else {
    v8::Local<v8::Object> window = v8::Object::New(isolate_);
    window
        ->Set(context, StringOf(isolate_, "id"),
              v8::Number::New(isolate_, static_cast<double>(result.id)))
        .Check();
    resolver->Resolve(context, window).Check();
  }
  open_li_.erase(at);
  if (!terminate_requested_.load()) {
      isolate_->PerformMicrotaskCheckpoint();
  }
}

void Runtime::InitImportMeta(v8::Local<v8::Context> context,
                             v8::Local<v8::Module> module,
                             v8::Local<v8::Object> meta) {
  meta->Set(context, StringOf(v8::Isolate::GetCurrent(), "url"),
            module->GetResourceName())
      .Check();
}

}  // namespace web0::host
