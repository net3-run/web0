#include "web0/client/host/runtime.h"

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/path_service.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "gin/public/v8_platform.h"
#include "url/origin.h"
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
#include "web0/client/config.h"
#include "web0/client/host/module_cache.h"
#include "web0/client/host/module_loader.h"
#include "web0/client/site.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/v8_util.h"
#include "web0/web0_buildflags.h"

namespace web0::host {

namespace {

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

// The one runtime of the process, while it is up: Start sets it, Stop clears
// it, and the callbacks that carry only a word of data find it here (1601).
Runtime* g_runtime = nullptr;

// The directory the modules of the script cache their code in (1901): under
// the cache directory of the user, or under the local application data on
// Windows, which has no DIR_CACHE key. Empty where the path service names
// neither; the runtime then compiles every module and caches none.
base::FilePath ModuleCacheDir() {
  base::FilePath root;
#if BUILDFLAG(IS_WIN)
  if (!base::PathService::Get(base::DIR_LOCAL_APP_DATA, &root)) {
    return base::FilePath();
  }
  root = root.AppendASCII("web0").AppendASCII("Cache");
#else
  if (!base::PathService::Get(base::DIR_CACHE, &root)) {
    return base::FilePath();
  }
#endif
  return root.AppendASCII("web0").AppendASCII("host-modules");
}

// The build the code cache of the script belongs to: the name and the version
// of the client. The name is the default one of the build, `web0`, taken
// before the script can rename the client with `name` of `web0:app`; the
// source hash of an entry and the source check V8 makes on the bytes keep a
// renamed client from reading the bytecode of another source.
std::string ModuleCacheBuildKey() {
  return absl::StrCat(ClientName(), "/", ClientVersion());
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
  // The code cache of the modules of the site (1901), shared with the loader
  // for the length of the runtime: no directory of the path service leaves
  // every module to the compiler.
  const base::FilePath cache_dir = ModuleCacheDir();
  if (!cache_dir.empty()) {
    module_cache_ =
        std::make_unique<ModuleCache>(cache_dir, ModuleCacheBuildKey());
  }
  loader_ = std::make_unique<ModuleLoader>(isolate_, context, site_, this,
                                           module_cache_.get());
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
    timer_li_.clear();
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
    if (module_cache_) {
      // The cache takes no new write from here. The writes already posted get
      // a moment to finish, so the entries of this run are on disk for the
      // run after; a write the wait misses is dropped at the shutdown of the
      // pool, and neither kind touches the isolate.
      module_cache_->Close();
      module_cache_->Drain();
      // One line of the counters, for the tests and the benchmarks (1901).
      if (test_) {
        Say(module_cache_->Summary(), false, false);
      } else {
        VLOG(1) << module_cache_->Summary();
      }
      module_cache_.reset();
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

#if BUILDFLAG(WEB0_DEV)
void Runtime::Rebuild(DoneCallback on_done) {
  // On the thread of the isolate, as Start and Stop are (2005). The run
  // before went at its precheck: its cleanup ran there, and its isolate went
  // with the holder, which was reset there too — a reload runs on, so the
  // holder goes on the thread that made the isolate, and Start makes the
  // next one (the snapshot of 2001 was refused; the rebuild is kNormal and
  // warms from the code cache of 1901). What carries over from here is the
  // Runtime itself, with the flags that pair the runs made fresh: the
  // terminate an interrupt asked for named the isolate that is gone, the run
  // before may have answered already, and the sink carries the life of one
  // run.
  terminate_requested_.store(false);
  done_ = false;
  on_done_ = std::move(on_done);
  alive_ = std::make_shared<std::atomic<bool>>(true);
  // The run that follows declares its own rules: the ones the run before
  // added with `allow` are its own, and `name`, `loadPlugin` and `allow`
  // answer as at the first start (2005). This is the one place where no run
  // can call them — the run before is stopped, the one that follows has not
  // started — and it is on the thread of the isolate, where the table of the
  // policy is written from.
  ResetPolicyForReload();
  // The counter of the timer ids keeps rising over the runs: an id a run
  // handed out never names a timer of the run that follows. The timers
  // themselves went with their table in Stop.
  Start();
}

void Runtime::PrecheckReload(base::OnceCallback<void(bool ok)> done) {
  // On the thread of the isolate (2005). The interrupt of the reload has done
  // its work by the time this task runs: where it caught the run in the
  // middle of a call, the terminate took the stack — the termination
  // exception is uncatchable by JavaScript (it unwinds past the implicit
  // catch of the module body), so the entry of the run is never rejected and
  // no `Done` of it comes late; its top level stays abandoned where it stood,
  // and its timers and event callbacks go on. Where it caught the run between
  // tasks, the request stays armed on the isolate — there is no API to disarm
  // it — and tears the next call of the run once, one callback lost. In both
  // cases nothing of the isolate asks for a cancel here: the sentinel of the
  // terminate is gone before this runs, and the flag below is the gate of
  // `keepAlive`, `exit`, `new_window` and `loadPlugin`, no more. No call of
  // the run can cross the answer: the services of the host and of the plugins
  // post to the one default sequence of the UI thread, so every call the old
  // run made lands before the caller hears that the compile passed (2005).
  bool ok = false;
  {
    v8::Isolate::Scope isolate_scope(isolate_);
    v8::HandleScope handle_scope(isolate_);
    v8::Local<v8::Context> context = context_.Get(isolate_);
    // The compile of the API asks for the context the isolate is in: it
    // enters the current one, and where there is none it reads through a
    // null — the entry of the run compiles under its own Context::Scope, and
    // the precheck compiles the same way (2005).
    v8::Context::Scope context_scope(context);
    terminate_requested_.store(false);
    v8::TryCatch try_catch(isolate_);
    v8::Local<v8::Module> module;
    if (loader_->Precheck(entry_).ToLocal(&module)) {
      ok = true;
    } else {
      // In the test mode the line goes to the standard output, where the
      // fixture reads it; everywhere else the log has it.
      Say("reload refused, the script that is up stays: " +
              Report(try_catch, context),
          false, true);
    }
  }
  if (ok) {
    // The compile said yes: the run that is up ends here, on the thread of
    // its isolate, before the UI hears of it. Nothing of it runs past this,
    // and no call of it can land on the UI past the answer of the precheck.
    // The isolate stays with holder_ only this long: the destructor of this
    // Runtime would let it go after the loop ended, but a reload runs on, so
    // the holder goes here, on the thread that made the isolate, and Rebuild
    // makes the next one.
    Stop();
    holder_.reset();
  }
  std::move(done).Run(ok);
}
#endif

// static
Runtime* Runtime::Self(const v8::FunctionCallbackInfo<v8::Value>& info) {
  return static_cast<Runtime*>(info.Data().As<v8::External>()->Value(
      v8::kExternalPointerTypeTagDefault));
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
void Runtime::HostAppEventMarker(void* /* data */,
                                 const AppEventPayload& /* payload */) {
  NOTREACHED() << "the app events of the startup script go through its "
                  "deliverer";
}

// static
void Runtime::DropHostAppEvent(void* data) {
  delete static_cast<HostAppEvent*>(data);
}

void Runtime::InitImportMeta(v8::Local<v8::Context> context,
                             v8::Local<v8::Module> module,
                             v8::Local<v8::Object> meta) {
  meta->Set(context, StringOf(v8::Isolate::GetCurrent(), "url"),
            module->GetResourceName())
      .Check();
}

}  // namespace web0::host
