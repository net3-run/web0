#ifndef WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
#define WEB0_CLIENT_BROWSER_MAIN_PARTS_H_

#include <memory>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/run_loop.h"
#include "content/public/browser/browser_main_parts.h"
#include "web0/client/host/host_services.h"
#include "web0/client/host_service_ui.h"
#include "web0/client/window_mgr.h"

namespace display {
class ScopedNativeScreen;
}

namespace web0 {

class Profile;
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

  // The windows of the process, for the parts of the client that see only a
  // WebContents: the navigation throttle finds the window that is loading.
  // Null before the first window and after the last.
  static WindowManager* WindowTable();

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
  // The startup script ended, and what it says is read here: a script that
  // opened no window leaves the app nothing to show.
  void HostDoneOnUi(bool ok, std::string error);
  // Ends the main message loop, from the UI thread, after the startup
  // script is stopped.
  void Quit();
  // Stops the host once, before //content shuts the in-process renderer
  // down (1601).
  void StopHostOnce();
  // `open` of `web0:window` from the startup script, on the UI thread. The result
  // goes back to the host thread, where the Promise is resolved.
  void OpenWindowOnUi(const host::OpenWindowOptions& ask,
                      host::OpenWindowCallback done);
  // `loadPlugin(...)` of `web0:app`, on the UI thread.
  void LoadPluginOnUi(const std::vector<std::string>& name_li,
                       host::LoadPluginCallback done);
  // `name(...)` of `web0:app`: the menus show the new name.
  void UpdateNameOnUi(const std::string& name);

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
  // The pointer the host thread and the posted UI tasks hold: made on the UI
  // thread, where the factory lives, and dropped when this goes.
  base::WeakPtr<BrowserMainParts> weak_self_;
  // Last: the callbacks of the host and the prewarm are bound to it.
  base::WeakPtrFactory<BrowserMainParts> weak_factory_{this};
};

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
