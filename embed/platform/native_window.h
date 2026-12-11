#ifndef WEB0_PLATFORM_NATIVE_WINDOW_H_
#define WEB0_PLATFORM_NATIVE_WINDOW_H_

#include <memory>
#include <string>

#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_ui_types.h"
#include "url/gurl.h"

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
  // The desktop shows through where the page paints nothing.
  bool transparent = false;
  // Above the windows of the other applications.
  bool on_top = false;
  // The mouse goes to the window below: this one hears none of it. The
  // keyboard still comes when the window has the focus.
  bool accept_events = true;
  // While the mouse goes below, the page still hears it move (1304).
  bool forward_mouse = false;
  // The user can resize the window by its edges.
  bool resizable = true;
};

// What the platform can do, as the client tells it to an application. A
// request for a capability that is false is refused with the reason, never
// quietly dropped (1301).
struct WindowCapabilities {
  bool multi_window = true;
  bool frameless = true;
  bool transparent = true;
  bool on_top = true;
  bool skip_taskbar = false;
  bool ignore_mouse = true;
  bool forward_mouse = true;
  bool move = true;
  bool drag = false;
  bool tray = false;
  // A window shows, hides and changes its shape after it came up.
  bool show_hide = true;
  bool live_shape = true;
};

// The capabilities of the platform this build runs on.
WindowCapabilities PlatformWindowCapabilities();

// What a window is doing now, as the page sees it.
enum class NativeWindowState {
  kNormal,
  kMinimized,
  kMaximized,
  kFullscreen,
};

// What the window tells about itself as it happens.
enum class NativeWindowEvent {
  kMoved,
  kResized,
  kFocused,
  kBlurred,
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

    // The window moved, was resized, or took the focus, or lost it.
    virtual void WindowEvent(NativeWindowEvent event) = 0;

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

  // Shows the window again after `Hide`, and takes it off the screen without
  // closing it. The page keeps running either way.
  virtual void Show() = 0;
  virtual void Hide() = 0;

  virtual void SetTitle(const std::u16string& title) = 0;

  // The runtime shape: what the window looks like once it is there. A
  // platform that cannot change one of them says so in its capabilities, and
  // the client refuses the change (1302).
  virtual void SetTransparent(bool transparent) = 0;
  // A title bar and the frame of the platform, or neither.
  virtual void SetDecorated(bool decorated) = 0;
  // The mouse reaches the window, or goes below it.
  virtual void SetAcceptEvents(bool accept) = 0;
  // The moves of the mouse still come while it goes below.
  virtual void SetForwardMouse(bool forward) = 0;

  // In front of the other windows.
  virtual void Activate() = 0;
  // Takes the focus and stays where it is.
  virtual void Focus() = 0;

  // The window covers the screen, or stops to.
  virtual void SetFullscreen(bool fullscreen) = 0;

  // The frame of the window, decorations and all, in screen points.
  virtual gfx::Rect GetWindowBoundsInScreen() const = 0;

  // The content area in screen points: what the page sees from its top left.
  virtual gfx::Rect GetContentBoundsInScreen() const = 0;

  // Puts the content area at `bounds`, in screen points. The platform adds
  // the offset of the frame, and keeps the minimum size.
  virtual void SetContentBoundsInScreen(const gfx::Rect& bounds) = 0;

  // Puts the top left of the content area at `origin`, in screen points. The
  // caller has coalesced the requests of a turn of the loop (1301).
  virtual void MoveTo(const gfx::Point& origin) = 0;

  // Sends the mouse to the window below, or stops sending it there.
  // `forward` keeps the moves while it is sent below, on the platforms that
  // can (macOS; the others say so in the capabilities).
  virtual void SetIgnoreMouse(bool ignore, bool forward) = 0;

  // Starts one move of the window by the system, for the platforms where the
  // client cannot set the position itself. Nothing where `drag` is false.
  virtual void StartDrag() = 0;

  virtual void Minimize() = 0;
  virtual void Maximize() = 0;
  virtual void Restore() = 0;
  virtual void SetResizable(bool resizable) = 0;
  virtual void SetOnTop(bool on_top) = 0;
  virtual NativeWindowState GetState() const = 0;
  // The window has the keyboard focus.
  virtual bool IsFocused() const = 0;
};

// The page left a key alone: the platform gets it, the menus of the
// application among them. True when the key went to the menus.
bool HandleUnhandledKey(const input::NativeWebKeyboardEvent& event);

// Opens `url` in the browser of the system. False where no browser took it.
bool OpenExternal(const GURL& url);

}  // namespace web0

#endif  // WEB0_PLATFORM_NATIVE_WINDOW_H_
