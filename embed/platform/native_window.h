#ifndef WEB0_PLATFORM_NATIVE_WINDOW_H_
#define WEB0_PLATFORM_NATIVE_WINDOW_H_

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/containers/span.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/native_ui_types.h"
#include "url/gurl.h"
#include "web0/include/web0_plugin.h"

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

// The range a content size takes: each side of `min` and `max` inside
// [0, kWindowMax], a side of 0 in `max` being the platform's limit. A min
// above the platform's limit is the limit, and a min above the max raises the
// max to it: a window below its least wrecks the view of its page (1303).
struct WindowSizeRange {
  gfx::Size min;
  gfx::Size max;
};

inline WindowSizeRange WindowSizeRangeOf(const gfx::Size& min,
                                         const gfx::Size& max) {
  const auto side = [](int lo, int hi, int cap) {
    lo = std::clamp(lo, 0, cap);
    hi = hi == 0 ? cap : std::clamp(hi, lo, cap);
    return std::pair<int, int>(lo, hi);
  };
  const std::pair<int, int> width =
      side(min.width(), max.width(), kWindowMaxWidth);
  const std::pair<int, int> height =
      side(min.height(), max.height(), kWindowMaxHeight);
  return WindowSizeRange{gfx::Size(width.first, height.first),
                         gfx::Size(width.second, height.second)};
}

// The content size `size` takes inside `range`.
inline gfx::Size ClampWindowSize(const gfx::Size& size,
                                 const WindowSizeRange& range) {
  return gfx::Size(
      std::clamp(size.width(), range.min.width(), range.max.width()),
      std::clamp(size.height(), range.min.height(), range.max.height()));
}

// The content size `size` takes between `min` and `max` (1303).
inline gfx::Size ClampWindowSize(const gfx::Size& size,
                                 const gfx::Size& min,
                                 const gfx::Size& max) {
  return ClampWindowSize(size, WindowSizeRangeOf(min, max));
}

// How a window comes up, the same on every platform.
struct NativeWindowOptions {
  // Of the content.
  gfx::Size size{kWindowWidth, kWindowHeight};
  gfx::Size min_size{kWindowMinWidth, kWindowMinHeight};
  // The most content size, where a side is not 0 (1303).
  gfx::Size max_size;
  // The content origin, in screen points, where the ask wrote one; a window
  // without one centers itself on the screen.
  gfx::Point origin;
  bool origin_have = false;
  bool center = true;
  // No title bar and no border: the page draws what it wants.
  bool frameless = false;
  // The window covers the screen as it comes up.
  bool fullscreen = false;
  // The desktop shows through where the page paints nothing.
  bool transparent = false;
  // Above the windows of the other applications.
  bool on_top = false;
  // The application stands out of the Dock and the menu bar while a window
  // like this one is up, and back in once the last of them is gone (1304).
  // macOS has no window out of the Dock: the switch is one for the whole
  // application, so every window that asks carries the application with it.
  bool skip_taskbar = false;
  // The mouse goes to the window below: this one hears none of it. The
  // keyboard still comes when the window has the focus.
  bool accept_events = true;
  // While the mouse goes below, the page still hears it move (1304).
  bool forward_mouse = false;
  // The user can resize the window by its edges.
  bool resizable = true;
  // The window takes the keyboard focus.
  bool focusable = true;
  // The text of the title bar until the page has one of its own (1303).
  std::u16string title;
  bool title_have = false;
  // The color the window shows under the page, packed 0xRRGGBBAA, where the
  // ask wrote one (1303). A transparent window shows through where the page
  // paints nothing, whatever this says.
  uint32_t background = 0;
  bool background_have = false;
  // The window comes up on the screen. A window that does not is shown by
  // the script, after the first document of it is ready (1303).
  bool show = true;
  // The window this one belongs above, 0 for none (1303).
  int64_t parent = 0;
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

// The name the JavaScript side writes of one capability, the member of
// `WindowCapabilities` it answers, and the bit of WEB0_PL_WINCAP_* it carries.
struct PlatformCap {
  const char* name;
  bool WindowCapabilities::*member;
  uint32_t bit;
};

inline constexpr PlatformCap kPlatformCapLi[] = {
    {"multi_window", &WindowCapabilities::multi_window,
     WEB0_PL_WINCAP_MULTI_WINDOW},
    {"frameless", &WindowCapabilities::frameless, WEB0_PL_WINCAP_FRAMELESS},
    {"transparent", &WindowCapabilities::transparent,
     WEB0_PL_WINCAP_TRANSPARENT},
    {"on_top", &WindowCapabilities::on_top, WEB0_PL_WINCAP_ON_TOP},
    {"skip_taskbar", &WindowCapabilities::skip_taskbar,
     WEB0_PL_WINCAP_SKIP_TASKBAR},
    {"ignore_mouse", &WindowCapabilities::ignore_mouse,
     WEB0_PL_WINCAP_IGNORE_MOUSE},
    {"forward_mouse", &WindowCapabilities::forward_mouse,
     WEB0_PL_WINCAP_FORWARD_MOUSE},
    {"move", &WindowCapabilities::move, WEB0_PL_WINCAP_MOVE},
    {"drag", &WindowCapabilities::drag, WEB0_PL_WINCAP_DRAG},
    {"tray", &WindowCapabilities::tray, WEB0_PL_WINCAP_TRAY},
    {"show_hide", &WindowCapabilities::show_hide, WEB0_PL_WINCAP_SHOW_HIDE},
    {"live_shape", &WindowCapabilities::live_shape,
     WEB0_PL_WINCAP_LIVE_SHAPE},
};

inline base::span<const PlatformCap> PlatformCapLi() {
  return kPlatformCapLi;
}

// The bits of WEB0_PL_WINCAP_* the platform can do.
inline uint32_t PlatformCapBits(const WindowCapabilities& cap) {
  uint32_t bits = 0;
  for (const PlatformCap& entry : kPlatformCapLi) {
    if (cap.*entry.member) {
      bits |= entry.bit;
    }
  }
  return bits;
}

// One taker more for an application out of the task bar, and one less. The
// policy of the application is a switch of the process on macOS: any window
// of `skip_taskbar` makes the whole client `NSApplicationActivationPolicy`
// Accessory, Dock icon and menu bar gone with it, and the last taker to let
// go puts it back to Regular. The tray item of 1305 takes through the same
// pair, so the two keep each other out of a flicker. The calls are for the
// UI thread alone, where every window is made and let go (1301).
void SkipTaskbarAcquire();
void SkipTaskbarRelease();

// What a window is doing now, as the page sees it.
enum class NativeWindowState {
  kNormal,
  kMinimized,
  kMaximized,
  kFullscreen,
};

struct NativeWindowStateEntry {
  int32_t abi;
  NativeWindowState state;
};

inline constexpr NativeWindowStateEntry kNativeWindowStateLi[] = {
    {WEB0_PL_SHOW_NORMAL, NativeWindowState::kNormal},
    {WEB0_PL_SHOW_MINIMIZED, NativeWindowState::kMinimized},
    {WEB0_PL_SHOW_MAXIMIZED, NativeWindowState::kMaximized},
    {WEB0_PL_SHOW_FULLSCREEN, NativeWindowState::kFullscreen},
};

inline base::span<const NativeWindowStateEntry> NativeWindowStateLi() {
  return kNativeWindowStateLi;
}

inline std::optional<NativeWindowState> StateOfAbi(int32_t abi) {
  for (const NativeWindowStateEntry& entry : kNativeWindowStateLi) {
    if (entry.abi == abi) {
      return entry.state;
    }
  }
  return std::nullopt;
}

inline int32_t AbiOfState(NativeWindowState state) {
  for (const NativeWindowStateEntry& entry : kNativeWindowStateLi) {
    if (entry.state == state) {
      return entry.abi;
    }
  }
  return WEB0_PL_SHOW_NORMAL;
}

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
    // The user, the system or the close box asked the window to close. True
    // where the window closes at once; false where the ask went out to the
    // subscribers of the page, and the close comes later through Close(),
    // or never, where one of them prevented it (1303).
    virtual bool CloseAsk();

    // The window has closed. The call comes from inside the native close:
    // the observer lets the window go later, not under the call.
    virtual void WindowClosed() = 0;

    // The window has left the fullscreen by a hand other than the client's
    // own: the system, or the user with its menu.
    virtual void WindowLeftFullscreen() = 0;

    // The user asked for the zoom of the page one preset up where `step` is
    // positive, one down where it is negative, or the size the page was laid
    // out for where it is 0.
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

  // Closes the window; the observer hears of it from inside. The window
  // closes here where nothing can prevent it; where a subscriber of the page
  // may, `CloseAsk` went out first, and the close comes later through this
  // same call (1303).
  virtual void Close() = 0;

  // Shows the window again after `Hide`, and takes it off the screen without
  // closing it. The page keeps running either way.
  virtual void Show() = 0;
  virtual void Hide() = 0;

  virtual void SetTitle(const std::u16string& title) = 0;

  // The color the window shows under the page, packed 0xRRGGBBAA (1303). A
  // transparent window keeps showing through where the page paints nothing.
  virtual void SetBackgroundColor(uint32_t background) = 0;

  // Takes `child` above this window and moves with it, where the platform
  // has windows that belong together (1303).
  virtual void AddChildWindow(NativeWindow* child) = 0;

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
  // The window takes the keyboard focus, or stays out of the key chain.
  virtual void SetFocusable(bool focusable) = 0;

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
