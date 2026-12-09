#ifndef WEB0_PLATFORM_NATIVE_WINDOW_H_
#define WEB0_PLATFORM_NATIVE_WINDOW_H_

#include <memory>
#include <string>

#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_ui_types.h"

namespace input {
struct NativeWebKeyboardEvent;
}

namespace web0 {

// The window where nothing says how it comes up, and the least it takes, in
// points.
constexpr int kWindowWidth = 1024;
constexpr int kWindowHeight = 768;
constexpr int kWindowMinWidth = 400;
constexpr int kWindowMinHeight = 300;
// The most a window takes. A larger one has no screen to come up on, and
// its page would ask for a backing store out of proportion.
constexpr int kWindowMaxWidth = 16384;
constexpr int kWindowMaxHeight = 16384;

// How a window comes up, the same on every platform.
struct NativeWindowOptions {
  // Of the content.
  gfx::Size size{kWindowWidth, kWindowHeight};
  gfx::Size min_size{kWindowMinWidth, kWindowMinHeight};
  // No title bar and no border: the page draws what it wants.
  bool frameless = false;
  // The window covers the screen as it comes up.
  bool fullscreen = false;
};

// The window of the platform around the native view of a WebContents. It
// tells its observer what happened to it; what goes then is the observer's.
class NativeWindow {
 public:
  class Observer {
   public:
    // The window has closed. The call comes from inside the native close:
    // the observer lets the window go later, not under the call.
    virtual void WindowClosed() = 0;

    // The window has left the fullscreen by a hand other than the client's
    // own: the system, or the user with its menu.
    virtual void WindowLeftFullscreen() = 0;

    // The user asked for the zoom of the page to move `step` presets, up
    // where it is positive and down where it is negative, or to be the one
    // the page was laid out for where it is 0.
    virtual void ZoomAsked(int step) = 0;

   protected:
    ~Observer() = default;
  };

  // A window on the screen with `view` in it, titled `title` until the page
  // has a title of its own.
  static std::unique_ptr<NativeWindow> Create(gfx::NativeView view,
                                              const NativeWindowOptions& opt,
                                              std::u16string title,
                                              Observer* observer);

  virtual ~NativeWindow() = default;

  // Closes the window; the observer hears of it from inside.
  virtual void Close() = 0;

  virtual void SetTitle(const std::u16string& title) = 0;

  // In front of the other windows.
  virtual void Activate() = 0;

  // The window covers the screen, or stops to.
  virtual void SetFullscreen(bool fullscreen) = 0;
};

// The page left a key alone: the platform gets it, the menus of the
// application among them. True when the key went to the menus.
bool HandleUnhandledKey(const input::NativeWebKeyboardEvent& event);

}  // namespace web0

#endif  // WEB0_PLATFORM_NATIVE_WINDOW_H_
