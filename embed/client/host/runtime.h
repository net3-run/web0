#ifndef WEB0_CLIENT_HOST_RUNTIME_H_
#define WEB0_CLIENT_HOST_RUNTIME_H_

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "base/functional/callback.h"
#include "base/timer/timer.h"
#include "gin/public/isolate_holder.h"
#include "url/gurl.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-persistent-handle.h"
#include "web0/client/host/host_services.h"
#include "web0/client/lifecycle.h"
#include "web0/web0_buildflags.h"

namespace web0 {
class PluginContext;
class Site;
}  // namespace web0

namespace web0::host {

class ModuleCache;
class ModuleLoader;

// The startup script of the app: an isolate of its own, on the host thread,
// with the globals ES modules bring and nothing of a page. It runs an entry
// module of `app://localhost/`; static and dynamic imports are modules of the
// site, and the one callback says whether the entry, including its top-level
// await, finished (1601).
class Runtime {
 public:
  using DoneCallback = base::OnceCallback<void(bool ok, std::string error)>;

  Runtime(Site* site,
          const GURL& entry,
          std::vector<std::string> arg_li,
          DoneCallback on_done,
          bool test,
          HostServices services);
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;
  ~Runtime();

  // Creates the isolate and the context and runs the entry. On the thread of
  // the isolate, once per run; the reload of the dev build re-enters it with
  // Rebuild (2005).
  void Start();

  // Lets timers, modules, the context and the isolate go. On the thread of
  // the isolate, before it ends.
  void Stop();

#if BUILDFLAG(WEB0_DEV)
  // Runs the entry again, on the thread of the isolate (2005): the rebuild
  // is the one of Start, with the flags and the sink of one run made fresh.
  // The cleanup and the isolate of the run before went at its precheck, so
  // there is nothing of it left here to let go. The run that follows answers
  // `on_done`. Only the dev build has it; nothing else re-enters Start.
  void Rebuild(DoneCallback on_done);
  // The compile of the entry of a reload (2005), on the thread of the
  // isolate, before anything of the run that is up is torn down: nothing of
  // it runs while the compile is on. A failure keeps the run that is up,
  // with an error on the output the test mode hears; a pass ends it here —
  // Stop and the isolate — before `ok` goes back to the caller on the runner
  // the callback was bound to.
  void PrecheckReload(base::OnceCallback<void(bool ok)> done);
#endif

  // Interrupts the script wherever it is. Any thread may call it; V8 allows
  // termination from another thread (1601).
  void Terminate();

  // The array `web0:app` exports as `arg_li`.
  v8::Local<v8::Array> MakeArgLi(v8::Local<v8::Context> context);
  // One export of `web0:app` the host answers (1603): the functions of the
  // application and the constants of the client. Every other module of the
  // client comes from `PluginContext::BindBuiltin`.
  v8::MaybeLocal<v8::Value> AppExportOf(std::string_view name,
                                        v8::Local<v8::Context> context);
  // What the plugins of the script are to its modules (1609): a name
  // `loadPlugin` asked for is loaded once its load came back, and a module
  // import of another name fails.
  enum class PluginState {
    // A `loadPlugin` call is on its way to the UI thread: an import would
    // bind a table that is about to move.
    kLoading,
    // The script asked for the plugin, and its load finished.
    kLoaded,
    // The script never asked for the plugin.
    kNone,
  };
  PluginState PluginStateOf(std::string_view name) const;
  // The plugin side of the context of the script: one context of the host,
  // made in Start and let go in Stop. Its `BindBuiltin` answers `web0:window`,
  // and its `Bind` the modules of the plugins (1603, 1609).
  PluginContext* plugin_context() { return plugin_context_.get(); }
  // The one runtime of the process, while it is up: the callbacks that carry
  // only a word of data find it here (1604, 1703).
  static Runtime* Get();
  // One uncaught error: the `error` subscribers hear it, or the log has it
  // as before (1604).
  void ReportError(const AppEventPayload& payload);
  // Reports the rejections of the runtime that no handler took (1604). Every
  // task of the runtime ends with this.
  void FlushUnhandled();

 private:
  // A callback a timer calls, with the arguments it was given.
  struct Call {
    v8::Global<v8::Function> fn;
    std::vector<v8::Global<v8::Value>> arg_li;
    // An interval that clearInterval names while its callback runs is let go
    // after the callback, not under it.
    bool firing = false;
    bool cleared = false;
  };

  // The timer of an entry: a one-shot fires once, and a repeating one until
  // clearInterval names it. The timers are held by pointer, for a timer of
  // base does not move and the table of the runtime does.
  using TimerPtr = std::variant<std::unique_ptr<base::OneShotTimer>,
                                std::unique_ptr<base::RepeatingTimer>>;

  // One timer of the script, by the id setTimeout or setInterval answered
  // with: the callback and the timer that fires it. The timer is the kind.
  // The callback is held by pointer: a callback that makes timers moves the
  // entries of the table, its own among them.
  struct TimerEntry {
    std::unique_ptr<Call> call;
    TimerPtr timer;

    bool is_interval() const {
      return std::holds_alternative<std::unique_ptr<base::RepeatingTimer>>(
          timer);
    }
  };

  // One subscription of the startup script to an app event (1604). The hub of
  // the events holds it by the pointer, and its drop is the only owner, as the
  // events of a window are.
  struct HostAppEvent {
    v8::Global<v8::Function> fn;
  };

  // A promise that was rejected with nobody listening (1604). It is held
  // from the reject on; when a task of the runtime ends, one that no handler
  // took in the meantime goes out as an `error` event.
  struct UnhandledReject {
    v8::Global<v8::Promise> promise;
    AppEventPayload payload;
  };

  // The globals: console, the timers, queueMicrotask.
  void Install(v8::Local<v8::Context> context);
  // One function of the runtime: its data is the runtime itself, and the
  // callback finds it through Self.
  v8::Local<v8::Function> MakeFunction(v8::Local<v8::Context> context,
                                      v8::FunctionCallback callback);
  void RunEntry();
  void CallWith(const Call& call);
  void FireTimeout(int id);
  void FireInterval(int id);
  void ClearTimer(int id, bool interval);
  int AddTimer(const v8::FunctionCallbackInfo<v8::Value>& info, bool interval);
  void Done(bool ok, std::string error);

  // Says a line of the script: the client log, or the standard output in the
  // test mode, as a page says its own.
  void Say(const std::string& text, bool warning, bool error);
  std::string Report(v8::TryCatch& try_catch, v8::Local<v8::Context> context);

  // The callbacks the template of the runtime has.
  static Runtime* Self(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void ConsoleInfo(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void ConsoleWarn(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void ConsoleError(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void SetTimeout(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void SetInterval(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void ClearTimeout(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void ClearInterval(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void QueueMicrotask(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppName(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppLoadPlugin(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppAllow(const v8::FunctionCallbackInfo<v8::Value>& info);
  // The directory of the OS application `dir` names (2006): one of the kinds
  // the constants of the module carry, joined with the name of the client.
  static void AppDirOf(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppKeepAlive(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppExit(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppOn(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppOff(const v8::FunctionCallbackInfo<v8::Value>& info);
  // The answer of the startup script for a `new_window` ask (1604). The data
  // of the function is the ask, as a word, so an answer kept past its event
  // names nothing live.
  static void AppNewWindowAnswer(
      const v8::FunctionCallbackInfo<v8::Value>& info);
  // Marks the `before_quit` ask of the data blocked (1604).
  static void AppPreventQuit(const v8::FunctionCallbackInfo<v8::Value>& info);
  // One app event of the startup script, on the host thread (1604).
  static void DeliverAppEvent(void* dispatch,
                              const AppEventCallback& cb,
                              const AppEventPayload& payload);
  // The marker and the drop of one subscription of the script: the deliveries
  // go through DeliverAppEvent, where the scopes of the runtime are up.
  static void HostAppEventMarker(void* data, const AppEventPayload& payload);
  static void DropHostAppEvent(void* data);
  // The data of the answer and of the prevent of an ask: the word a script
  // holds, without the kind, for the external pointer of V8 holds a canonical
  // address and an id of the process is no address (1707).
  static void* AskData(uint64_t request);
  static uint64_t AskOf(v8::Local<v8::Data> data);
  // V8 says a promise was rejected (1604): one with no handler is held until
  // a task of the runtime ends, one whose handler arrived late is forgotten.
  static void OnPromiseReject(v8::PromiseRejectMessage message);
  // Plugins asked for, on their way to the UI thread.
  void PluginsLoaded(uint64_t load_id,
                     const std::vector<std::string>& name_li,
                     PluginLoadResult result);
  static void InitImportMeta(v8::Local<v8::Context> context,
                             v8::Local<v8::Module> module,
                             v8::Local<v8::Object> meta);

  Site* site_;
  GURL entry_;
  DoneCallback on_done_;
  bool test_;
  std::vector<std::string> arg_li_;
  HostServices services_;
  bool started_ = false;
  bool done_ = false;
  std::unique_ptr<gin::IsolateHolder> holder_;
  v8::Isolate* isolate_ = nullptr;
  std::atomic<v8::Isolate*> isolate_atomic_{nullptr};
  std::atomic<bool> terminate_requested_{false};
  v8::Global<v8::Context> context_;
  // The code cache of the modules of the script, from Start to Stop (1901):
  // nothing where the cache directory of the user is not known. It stands
  // before the loader, its user, so a destructor without Stop lets the loader
  // go first.
  std::unique_ptr<ModuleCache> module_cache_;
  std::unique_ptr<ModuleLoader> loader_;
  int next_id_ = 1;
  // The timers of the script, by the id it holds: a fire, a clear and an add
  // each look the table up once.
  absl::flat_hash_map<int, TimerEntry> timer_li_;
  // The promises of the `loadPlugin` calls, by the id of the load.
  absl::flat_hash_map<uint64_t, v8::Global<v8::Object>> plugin_li_;
  // The plugins the script named in `loadPlugin`, and the loads still on
  // their way, by name (1609): a module binds a function of the table only
  // once no load is under way, and only for a name the script asked for.
  absl::flat_hash_set<std::string> plugin_allow_li_;
  absl::flat_hash_map<std::string, int> plugin_wait_li_;
  // The plugin side of the context of the script, from Start to Stop.
  std::unique_ptr<PluginContext> plugin_context_;
  // False once Stop ran: an app event that was already queued finds no sink.
  std::shared_ptr<std::atomic<bool>> alive_ =
      std::make_shared<std::atomic<bool>>(true);
  // The rejections no handler has taken (1604), until a task of the runtime
  // ends.
  std::vector<UnhandledReject> reject_li_;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_RUNTIME_H_
