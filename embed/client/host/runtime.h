#ifndef WEB0_CLIENT_HOST_RUNTIME_H_
#define WEB0_CLIENT_HOST_RUNTIME_H_

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/functional/function_ref.h"
#include "base/timer/timer.h"
#include "gin/public/isolate_holder.h"
#include "url/gurl.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-persistent-handle.h"
#include "web0/client/host/host_services.h"
#include "web0/client/lifecycle.h"

namespace web0 {
class Site;
}  // namespace web0

namespace web0::host {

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
  // the isolate, once.
  void Start();

  // Lets timers, modules, the context and the isolate go. On the thread of
  // the isolate, before it ends.
  void Stop();

  // Interrupts the script wherever it is. Any thread may call it; V8 allows
  // termination from another thread (1601).
  void Terminate();

  // The function `web0:window` exports as `open`: the client brings the
  // module, the runtime brings the function (1607).
  v8::Local<v8::Function> MakeWindowOpen(v8::Local<v8::Context> context);
  // The functions and the arrays `web0:app` exports.
  v8::Local<v8::Function> MakeAppName(v8::Local<v8::Context> context);
  v8::Local<v8::Function> MakeAppLoadPlugin(v8::Local<v8::Context> context);
  v8::Local<v8::Function> MakeAppAllow(v8::Local<v8::Context> context);
  // The lifecycle calls of `web0:app` (1604): keep-alive, exit and the app
  // events. The main script alone sees them.
  v8::Local<v8::Function> MakeAppKeepAlive(v8::Local<v8::Context> context);
  v8::Local<v8::Function> MakeAppExit(v8::Local<v8::Context> context);
  v8::Local<v8::Function> MakeAppOn(v8::Local<v8::Context> context);
  v8::Local<v8::Function> MakeAppOff(v8::Local<v8::Context> context);
  v8::Local<v8::Array> MakeArgLi(v8::Local<v8::Context> context);
  // One export of a module of the client the startup script imports (1603):
  // the builtin table says which names belong to the main script.
  v8::MaybeLocal<v8::Value> MakeBuiltinExport(std::string_view module,
                                              std::string_view name,
                                              v8::Local<v8::Context> context);
  // The Error object of one uncaught error, for the `error` event (1604).
  // The deliverer of the window events reports through these too.
  static AppEventPayload ErrorPayloadOf(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        v8::Local<v8::Value> error);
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

  // A promise that was rejected with nobody listening (1604). It is held
  // from the reject on; when a task of the runtime ends, one that no handler
  // took in the meantime goes out as an `error` event.
  struct UnhandledReject {
    v8::Global<v8::Promise> promise;
    AppEventPayload payload;
  };

  // The globals: console, the timers, queueMicrotask.
  void Install(v8::Local<v8::Context> context);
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
  static void WindowOpen(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppName(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppLoadPlugin(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppAllow(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppKeepAlive(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppExit(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppOn(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void AppOff(const v8::FunctionCallbackInfo<v8::Value>& info);
  // The options of `open`, read into `ask` (1604). The url is taken where
  // the caller wrote one: `open` wants it, and the `answer` of a
  // `new_window` ask may leave it out and take the one of the request. False,
  // with a TypeError thrown, where an option is of the wrong kind.
  static bool ReadOpenOptions(v8::Isolate* isolate,
                              v8::Local<v8::Context> context,
                              v8::Local<v8::Object> options,
                              OpenWindowOptions* ask);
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
  // V8 says a promise was rejected (1604): one with no handler is held until
  // a task of the runtime ends, one whose handler arrived late is forgotten.
  static void OnPromiseReject(v8::PromiseRejectMessage message);
  // The UI thread made the window, or did not: the host thread resolves the
  // Promise of `open` of `web0:window`.
  void Opened(int open_id, OpenWindowResult result);
  // Plugins asked for, on their way to the UI thread.
  void PluginsLoaded(int load_id, PluginLoadResult result);
  // Settles one promise the UI thread answered, with the error of the call or
  // the value `value_of` gives the success.
  void SettlePromise(
      std::map<int, v8::Global<v8::Object>>& promise_li,
      int id,
      std::string_view error,
      base::FunctionRef<v8::Local<v8::Value>(v8::Isolate*,
                                            v8::Local<v8::Context>)> value_of);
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
  std::unique_ptr<ModuleLoader> loader_;
  int next_id_ = 1;
  // A timeout and an interval both keep their callback here until cleared.
  std::map<int, Call> timeout_li_;
  std::map<int, Call> interval_li_;
  std::map<int, std::unique_ptr<base::OneShotTimer>> timeout_timer_li_;
  std::map<int, std::unique_ptr<base::RepeatingTimer>> interval_timer_li_;
  // The resolver of each `open` of `web0:window` still waiting on the UI thread.
  std::map<int, v8::Global<v8::Object>> open_li_;
  std::map<int, v8::Global<v8::Object>> plugin_li_;
  int next_open_ = 1;
  int next_plugin_load_ = 1;
  // The rejections no handler has taken (1604), until a task of the runtime
  // ends.
  std::vector<UnhandledReject> reject_li_;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_RUNTIME_H_
