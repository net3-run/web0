#ifndef WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
#define WEB0_CLIENT_BROWSER_MAIN_PARTS_H_

#include <memory>
#include <vector>

#include "base/functional/callback.h"
#include "base/run_loop.h"
#include "content/public/browser/browser_main_parts.h"
#include "web0/client/window.h"

namespace display {
class ScopedNativeScreen;
}

namespace web0 {

class Profile;

// The steps of the startup and of the shutdown of the browser process that
// //content hands to its embedder: what every window shares, and the windows.
// The client runs until its last window is gone.
class BrowserMainParts : public content::BrowserMainParts,
                         public Window::Observer {
 public:
  BrowserMainParts();
  BrowserMainParts(const BrowserMainParts&) = delete;
  BrowserMainParts& operator=(const BrowserMainParts&) = delete;
  ~BrowserMainParts() override;

  // Closes every window. Each one reports back, and the last one ends the
  // main message loop: //content shuts the process down from there, step by
  // step. Safe from a native callback, as the quit of the application is.
  static void RequestQuit();

 private:
  // content::BrowserMainParts:
  void PreCreateMainMessageLoop() override;
  int PreMainMessageLoopRun() override;
  void WillRunMainMessageLoop(
      std::unique_ptr<base::RunLoop>& run_loop) override;
  void PostMainMessageLoopRun() override;

  // Window::Observer:
  void WindowOpened(std::unique_ptr<Window> window) override;
  void WindowClosed(Window* window) override;

  // Lets a closed window go, and ends the loop after the last one.
  void WindowDrop(Window* window);

  // What every window shares: the storage, the network context, and the one
  // renderer host of the single process.
  std::unique_ptr<Profile> profile_;
  // The displays, as //content and Blink read them.
  std::unique_ptr<display::ScopedNativeScreen> screen_;
  std::vector<std::unique_ptr<Window>> window_li_;
  // Ends the main message loop. There from the start of the loop to its end.
  base::OnceClosure quit_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_MAIN_PARTS_H_
