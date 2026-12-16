#ifndef WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
#define WEB0_CLIENT_BROWSER_MAIN_PARTS_H_

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/location.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "base/timer/timer.h"
#include "content/public/browser/browser_main_parts.h"
#include "content/public/browser/browser_thread.h"
#include "url/gurl.h"
#include "web0/client/host/host_services.h"
#include "web0/client/host/runtime.h"
#include "web0/client/host_service_ui.h"
#include "web0/client/lifecycle.h"
#include "web0/client/window_mgr.h"
#include "web0/web0_buildflags.h"

namespace display {
class ScopedNativeScreen;
}

namespace web0 {

class Profile;
class Window;
namespace host {
class HostThread;
class Prewarm;
}  // namespace host

// The steps of the startup and of the shutdown of the browser process that
// //content hands to its embedder: what every window shares, and the window
// manager the client runs until its last window is gone.
class BrowserMainParts : public content::BrowserMainParts,
                         public WindowManager::Observer {
 public:
  BrowserMainParts();
  BrowserMainParts(const BrowserMainParts&) = delete;
  BrowserMainParts& operator=(const BrowserMainParts&) = delete;
  ~BrowserMainParts() override;

  // Closes every window. Each one reports back, and the last one ends the
  // main message loop: //content shuts the process down from there, step by
  // step. Safe from a native callback, as the quit of the application is.
  static void RequestQuit();

  // A URL the system handed the application (2006): one `open_url` event to
  // the subscribers of the startup script, on the thread the hub delivers
  // on. Safe from a native callback, as the deep links of the system are.
  static void OpenUrlOnUi(const std::string& url);

  // The windows of the process, for the parts of the client that see only a
  // WebContents: the navigation throttle finds the window that is loading.
  // Null before the first window and after the last.
  static WindowManager* WindowTable();

  // A page asked for a window, and the startup script has a `new_window`
  // subscriber: the ask goes to it on the host thread, and its answer, or
  // two seconds, decides on the UI thread (1604). The page gets nothing from
  // its window.open either way. On the UI thread.
  static void AskNewWindow(Window* opener,
                           const GURL& target_url,
                           const std::string& frame_name,
                           bool user_gesture,
                           bool has_width,
                           bool has_height,
                           int width,
                           int height);

 private:
  // content::BrowserMainParts:
  void PreCreateMainMessageLoop() override;
  int PreMainMessageLoopRun() override;
  void WillRunMainMessageLoop(
      std::unique_ptr<base::RunLoop>& run_loop) override;
  void PostMainMessageLoopRun() override;

  // WindowManager::Observer:
  void WindowClosed(const WindowHandle& window) override;
  void AllWindowsClosed() override;
  void WindowEvent(const WindowEventInfo& event) override;
  // The close box or the system asked a window of the client to close: the
  // close subscribers of the page hear of it, and the answer closes the
  // window, or keeps it (1303).
  bool WindowCloseRequested(Window* window) override;
  void CloseDecidedOnUi(int64_t id, uint32_t generation, bool allowed);

  // The renderer is ready: the startup script can have its isolate (1601).
  void StartHost();
  // The callback of one run of the startup script: a fresh one each time, for
  // the runtime answers once with it, and the dev build answers with it
  // again after every reload (2005).
  host::Runtime::DoneCallback HostDoneCallback();
  // The startup script ended, and what it says is read here: a script that
  // opened no window leaves the app nothing to show.
  void HostDoneOnUi(bool ok, std::string error);
  // Ends the main message loop, from the UI thread, after the startup
  // script is stopped.
  void Quit();
  // Stops the host once, before //content shuts the in-process renderer
  // down (1601).
  void StopHostOnce();
  // `loadPlugin(...)` of `web0:app`, on the UI thread.
  void LoadPluginOnUi(const std::vector<std::string>& name_li,
                      host::LoadPluginCallback done);
  // `name(...)` of `web0:app`: the menus show the new name.
  void UpdateNameOnUi(const std::string& name);

  // The exit flow of the application (1604). `code`, where it is there, is
  // what the process exits with; with it there is no `before_quit`, for
  // `exit(code)` is the word of the script itself. Otherwise the script may
  // hold the exit for a while: its answer, or two seconds, decides.
  void BeginExit(std::optional<int> code, bool ask);
  // The exit goes on: every window closes, and the last one ends the loop.
  void ContinueExit();
  // The last window is gone, and the script has heard of it (1604).
  void AfterAllWindowsClosed();
  // `RequestQuit`, once the script heard of the windows.
  void RequestQuitOnUi();
  // The app has no window and no source keeps it alive: the exit flow starts.
  // Shared by the close of the last window, the release of the last
  // keep-alive source and the end of the startup script (1604).
  void MaybeExitOnIdle();
  // Delivers `window_all_closed` to the subscribers, or runs `done` at once
  // where there is none. `done` runs on the UI thread, after every callback
  // of the delivery (1604).
  void DeliverAllWindowsClosed(base::OnceClosure done);
  // The `before_quit` ask: every callback of the script ran, or the
  // deadline of two seconds came, whichever was first.
  void QuitAskDoneOnUi();
  void QuitAskTimeoutOnUi();
  // The answer of the script for a `new_window` ask, and its deadline
  // (1604).
  void NewWindowAnswerOnUi(uint64_t request, bool open, WindowOp ask);
  void NewWindowTimeoutOnUi(uint64_t request);
  // `keepAlive(on)` and `exit(code)` of `web0:app`, on the UI thread (1604).
  void KeepAliveOnUi(bool on);
  // The tray of a plugin holds the app up, on the UI thread (2003): the host
  // service wakes this when the count may have changed, and the count itself
  // is read here.
  void KeepAliveTrayOnUi();
  void ExitOnUi(int code);

#if BUILDFLAG(WEB0_DEV)
  // The `reload` line of the dev build came in (2005), on the UI thread: the
  // script is interrupted and the entry that would follow is compiled first.
  // One reload at a time.
  void ReloadHostOnUi();
  // The compile answered (2005): false keeps the run that is up and ends the
  // reload; true releases the keep-alive of the run before — which stopped at
  // its precheck — voids its window asks and closes its windows, or hands the
  // rebuild to the host thread at once where there was no window.
  void OnReloadPrecheckedOnUi(bool ok);
  // Hands the rebuild of the isolate to the host thread (2005): from the last
  // window of the run before being gone, or straight from the precheck where
  // there was no window. kDrain goes in, kHanded comes out.
  void ReloadHandoffOnUi();
  // The rebuild returned on the host thread: the run that follows is up
  // (2005).
  void OnReloadDoneOnUi();
#endif

  // One service of the host thread: `method` runs on the UI thread with the
  // arguments of the call, once these parts are there. `closed` answers a
  // call that finds the client on its way out, where the call has an answer.
  template <typename... Arg>
  auto PostToUi(void (BrowserMainParts::*method)(Arg...),
                base::RepeatingCallback<void(Arg...)> closed = {}) {
    return base::BindRepeating(
        [](base::WeakPtr<BrowserMainParts> parts,
           void (BrowserMainParts::*method)(Arg...),
           base::RepeatingCallback<void(Arg...)> closed, Arg... arg) {
          if (!parts.MaybeValid()) {
            if (closed) {
              closed.Run(std::move(arg)...);
            }
            return;
          }
          content::GetUIThreadTaskRunner({})->PostTask(
              FROM_HERE, base::BindOnce(method, parts, std::move(arg)...));
        },
        weak_self_, method, std::move(closed));
  }

  // What every window shares: the storage, the network context, and the one
  // renderer host of the single process.
  std::unique_ptr<Profile> profile_;
  // The displays, as //content and Blink read them.
  std::unique_ptr<display::ScopedNativeScreen> screen_;
  // The renderer of the single process, and the startup script on its own
  // thread.
  std::unique_ptr<host::Prewarm> prewarm_;
  std::unique_ptr<host::HostThread> host_;
  // The windows of the client, all on the UI thread.
  std::unique_ptr<WindowManager> window_mgr_;
  // The UI side of the plugin window calls (1302), from before the first
  // context to the shutdown of the client.
  scoped_refptr<HostServiceUi> host_ui_;
  // The loop asked to end before it was there to end.
  bool quit_requested_ = false;
  // What the process exits with. The entry of the startup script failing is
  // 1 (1601); `exit(code)` of `web0:app` is 1604.
  int exit_code_ = 0;
  // Ends the main message loop. There from the start of the loop to its end.
  base::OnceClosure quit_;
  // The exit flow of 1604 is under way: windows are closing for it, and
  // nothing starts a second one.
  bool quitting_ = false;
#if BUILDFLAG(WEB0_DEV)
  // The phases of one reload of the startup script (2005), all event driven:
  // the line accepted and the precheck on its way (kPrecheck), the compile
  // passed and the windows of the run before draining (kDrain), the rebuild
  // on its way to the host thread (kHanded). Only kNone accepts a reload,
  // the exit on idle waits in the other three, and every exit and shutdown
  // path ends a reload at kNone.
  enum class ReloadPhase { kNone, kPrecheck, kDrain, kHanded };
  ReloadPhase reload_ = ReloadPhase::kNone;
#endif
  // The `before_quit` ask under way, with its deadline. 0 where there is
  // none.
  uint64_t quit_ask_ = 0;
  std::unique_ptr<base::OneShotTimer> quit_timer_;
  // The `new_window` asks under way (1604), by the id of the ask: what the
  // answer needs of the request, and its deadline.
  struct NewWindowAsk {
    GURL url;
    int64_t opener_id = 0;
    std::unique_ptr<base::OneShotTimer> deadline;
  };
  absl::flat_hash_map<uint64_t, NewWindowAsk> new_window_li_;
  // The pointer the host thread and the posted UI tasks hold: made on the UI
  // thread, where the factory lives, and dropped when this goes.
  base::WeakPtr<BrowserMainParts> weak_self_;
  // Last: the callbacks of the host and the prewarm are bound to it.
  base::WeakPtrFactory<BrowserMainParts> weak_factory_{this};
};

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
