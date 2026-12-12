#import "web0/platform/mac/window_mac.h"

#import <Cocoa/Cocoa.h>
#import <dispatch/dispatch.h>

#include <utility>

#include "base/check.h"
#include "base/memory/ptr_util.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/sys_string_conversions.h"
#include "web0/platform/native_window.h"

// What the owner of the window hears from it.
@interface Web0Window ()
// Runs once, after the window has closed.
@property(nonatomic, copy) void (^onClose)(void);
// Runs when the window is out of the fullscreen and the client did not ask.
@property(nonatomic, copy) void (^onLeaveFullscreen)(void);
// Runs when the user asks for the zoom of the page to move this many presets
// up, or down where negative.
@property(nonatomic, copy) void (^onZoom)(NSInteger);
// Runs when the window moves, is resized, or takes or loses the focus.
@property(nonatomic, copy) void (^onEvent)(NSInteger);
// Runs when the close box or the system asks the window to close, before it
// does. YES, and the window goes; NO, and the ask went to the page, whose
// answer closes the window later, or keeps it (1303).
@property(nonatomic, copy) BOOL (^onCloseAsk)(void);
@end

@implementation Web0Window {
  void (^_onClose)(void);
  void (^_onLeaveFullscreen)(void);
  void (^_onZoom)(NSInteger);
  void (^_onEvent)(NSInteger);
  BOOL (^_onCloseAsk)(void);
  BOOL _focusable;
}

@synthesize onClose = _onClose;
@synthesize onLeaveFullscreen = _onLeaveFullscreen;
@synthesize onZoom = _onZoom;
@synthesize onEvent = _onEvent;
@synthesize onCloseAsk = _onCloseAsk;

- (instancetype)init {
  self = [super init];
  if (self) {
    // The window takes the keyboard focus until the owner says no.
    _focusable = YES;
  }
  return self;
}

- (BOOL)focusable {
  return _focusable;
}

- (void)setFocusable:(BOOL)focusable {
  _focusable = focusable;
}

// The close box and closeFromMenu: come here first. The owner says whether
// the window may close at once: where a subscriber of the page may prevent
// the close, the ask went out, and the answer closes the window later, or
// keeps it.
- (BOOL)windowShouldClose:(id)sender {
  if (self.onCloseAsk) {
    return self.onCloseAsk();
  }
  return YES;
}

- (void)closeFromMenu:(id)sender {
  // performClose: names the window to windowShouldClose:, not its sender.
  if ([self windowShouldClose:self]) {
    [self close];
  }
}

// The zoom of the page is the client's to do: the window only says what
// was asked of it.
- (void)actualSizeInPage:(id)sender {
  [self zoomBy:0];
}

- (void)zoomInPage:(id)sender {
  [self zoomBy:1];
}

- (void)zoomOutInPage:(id)sender {
  [self zoomBy:-1];
}

- (void)zoomBy:(NSInteger)step {
  if (self.onZoom) {
    self.onZoom(step);
  }
}

// A window with no border takes the keyboard as any other: a bare NSWindow
// without one takes none. A window the ask made unfocusable stays out of the
// key chain (1303).
- (BOOL)canBecomeKeyWindow {
  return _focusable;
}

- (BOOL)canBecomeMainWindow {
  return _focusable;
}

// Once: the handler is taken out before it runs, so the close of a closed
// window, or its owner letting it go, tells nothing twice.
- (void)windowWillClose:(NSNotification*)notification {
  void (^onClose)(void) = self.onClose;
  self.onClose = nil;
  if (onClose) {
    onClose();
  }
}

// A page of the client in the fullscreen of this window goes out of it too.
- (void)windowDidExitFullScreen:(NSNotification*)notification {
  void (^onLeaveFullscreen)(void) = self.onLeaveFullscreen;
  if (onLeaveFullscreen) {
    onLeaveFullscreen();
  }
}

- (void)reportEvent:(NSInteger)event {
  if (self.onEvent) {
    self.onEvent(event);
  }
}

- (void)windowDidMove:(NSNotification*)notification {
  [self reportEvent:0];
}

- (void)windowDidResize:(NSNotification*)notification {
  [self reportEvent:1];
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
  [self reportEvent:2];
}

- (void)windowDidResignKey:(NSNotification*)notification {
  [self reportEvent:3];
}

@end

namespace web0 {

namespace {

// The height of the first screen. The window server counts the frames of the
// windows from its top left, and the origin of a screen from its bottom left.
// The parameter notification is the one thing that changes it: a display
// added or a resolution set.
CGFloat ScreenTop() {
  static CGFloat top = 0;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    top = NSHeight([NSScreen screens].firstObject.frame);
    [NSNotificationCenter.defaultCenter
        addObserverForName:NSApplicationDidChangeScreenParametersNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification* notification) {
                  top = NSHeight([NSScreen screens].firstObject.frame);
                }];
  });
  return top;
}

// The rectangle of a frame or a content area, in the screen points of the
// client: the top left of the content.
gfx::Rect ToScreenPoints(NSRect rect) {
  return gfx::Rect(NSMinX(rect), ScreenTop() - NSMaxY(rect), NSWidth(rect),
                   NSHeight(rect));
}

// The rectangle the window server takes for the same points.
NSRect ToWindowServer(gfx::Rect rect) {
  return NSMakeRect(rect.x(), ScreenTop() - rect.y() - rect.height(),
                    rect.width(), rect.height());
}

// The windows that stand out of the Dock hold the count here. macOS has no
// window out of the Dock: NSApplicationActivationPolicy belongs to the
// process, and Accessory is "The application doesn't appear in the Dock and
// doesn't have a menu bar, but it may be activated programmatically or by
// clicking on one of its windows" (Apple, NSApplication.ActivationPolicy).
// So a window of `skip_taskbar` takes the whole application out with it, and
// the tray item of 1305 takes through the same count, by SkipTaskbarAcquire
// and SkipTaskbarRelease on the UI thread.
int g_skip_taskbar = 0;

// Puts the policy of the application where the count wants it. Only the turn
// that actually changes the policy calls the system, and the ask is left
// alone where the system refuses it: setActivationPolicy "Attempts to
// modify the app's activation policy" (Apple) and answers NO there, so the
// old policy stands.
void UpdateAppPolicy() {
  const NSApplicationActivationPolicy wanted =
      g_skip_taskbar > 0 ? NSApplicationActivationPolicyAccessory
                         : NSApplicationActivationPolicyRegular;
  if ([NSApp activationPolicy] == wanted) {
    return;
  }
  [NSApp setActivationPolicy:wanted];
}

}  // namespace

// The window of macOS: an NSWindow around the native view of a WebContents,
// the way content_shell has it. Objective-C++ keeps the count of the window
// here.
class WindowMac final : public NativeWindow {
 public:
  // A window on the screen with `view` in it.
  WindowMac(gfx::NativeView view,
            const NativeWindowOptions& opt,
            std::u16string title,
            Observer* observer)
      : observer_(observer) {
    // The ask of a window out of the Dock is one for the application while
    // the window is up, counted from the first turn of the constructor, a
    // window of `show: false` included (1304).
    if (opt.skip_taskbar) {
      skip_taskbar_ = true;
      ++g_skip_taskbar;
      UpdateAppPolicy();
    }
    NSUInteger style = NSWindowStyleMaskBorderless;
    if (!opt.frameless) {
      style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
              NSWindowStyleMaskMiniaturizable;
      if (opt.resizable) {
        style |= NSWindowStyleMaskResizable;
      }
    } else if (opt.resizable) {
      style |= NSWindowStyleMaskResizable;
    }
    window_ = [[Web0Window alloc]
        initWithContentRect:NSMakeRect(0, 0, opt.size.width(),
                                       opt.size.height())
                  styleMask:style
                    backing:NSBackingStoreBuffered
                      defer:NO];
    CHECK(window_);
    // A window let go of too small wrecks the view bindings of its page.
    window_.contentMinSize =
        NSMakeSize(opt.min_size.width(), opt.min_size.height());
    if (opt.max_size.width() > 0 || opt.max_size.height() > 0) {
      const CGFloat max_w =
          opt.max_size.width() > 0 ? opt.max_size.width() : CGFLOAT_MAX;
      const CGFloat max_h =
          opt.max_size.height() > 0 ? opt.max_size.height() : CGFLOAT_MAX;
      window_.contentMaxSize = NSMakeSize(max_w, max_h);
    }
    window_.focusable = opt.focusable;
    // The color the ask wrote, else the one of a transparent window, else
    // the one of the system. Where both apply, the ask wins under the page
    // and the desktop shows through where the page paints nothing.
    if (opt.background_have) {
      ApplyBackgroundColor(opt.background);
    } else if (opt.transparent) {
      window_.opaque = NO;
      window_.backgroundColor = NSColor.clearColor;
    }
    if (opt.on_top) {
      window_.level = NSFloatingWindowLevel;
    }
    if (!opt.accept_events) {
      [window_ setIgnoresMouseEvents:YES];
      [window_ setAcceptsMouseMovedEvents:opt.forward_mouse];
    }
    // The fullscreen of a page is the fullscreen of the window.
    window_.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    // The window is kept here: a closed one does not let go of itself
    // behind this object's back.
    window_.releasedWhenClosed = NO;
    window_.delegate = window_;
    window_.contentView = view.GetNativeNSView();
    window_.title = base::SysUTF16ToNSString(title);
    // The ask of the close box and of the system: the owner says whether the
    // window closes at once, or the page may prevent it (1303).
    window_.onCloseAsk = ^BOOL {
      return observer_->CloseAsk() ? YES : NO;
    };
    window_.onClose = ^{
      Closed();
    };
    window_.onLeaveFullscreen = ^{
      LeftFullscreen();
    };
    window_.onZoom = ^(NSInteger step) {
      // The presets are counted on the fingers of one hand.
      observer_->ZoomAsked(static_cast<int>(step));
    };
    window_.onEvent = ^(NSInteger event) {
      observer_->WindowEvent(static_cast<NativeWindowEvent>(event));
    };
    // Where the ask put the content origin, it is there; else the window
    // centers itself.
    if (opt.origin_have) {
      const NSRect content =
          ToWindowServer(gfx::Rect(opt.origin, opt.size));
      [window_ setFrame:[window_ frameRectForContentRect:content]
                display:YES];
    } else if (opt.center) {
      [window_ center];
    }
    // A window of `show: false` stays off the screen, and the script shows
    // it once the first document of it is ready (1303).
    if (opt.show) {
      [window_ makeKeyAndOrderFront:nil];
    }
    if (opt.fullscreen) {
      // A window goes to the fullscreen once it is on screen: the toggle is
      // for the turn of the loop after this one, and a shape that asks it to
      // stop before it ran cancels it (1303).
      fullscreen_pending_ = true;
      [window_ performSelector:@selector(toggleFullScreen:)
                    withObject:nil
                    afterDelay:0];
    }
  }

  WindowMac(const WindowMac&) = delete;
  WindowMac& operator=(const WindowMac&) = delete;

  ~WindowMac() override {
    // The owner lets the window go: nothing is told, and no block of the
    // window names this object again (1303).
    window_.onClose = nil;
    window_.onCloseAsk = nil;
    window_.onLeaveFullscreen = nil;
    window_.onZoom = nil;
    window_.onEvent = nil;
    [NSObject cancelPreviousPerformRequestsWithTarget:window_];
    [window_ close];
    // The last window out of the Dock puts the application back into it, on
    // this same turn of the UI thread (1304).
    if (skip_taskbar_) {
      --g_skip_taskbar;
      UpdateAppPolicy();
    }
  }

  // NativeWindow:
  void Close() override {
    // Closed() runs from inside. The window lives on a local for the time
    // of the call, whoever lets go of what in there.
    Web0Window* window = window_;
    [window close];
  }

  void Show() override { BringToFront(); }

  void Hide() override { [window_ orderOut:nil]; }

  void SetTitle(const std::u16string& title) override {
    window_.title = base::SysUTF16ToNSString(title);
  }

  void SetBackgroundColor(uint32_t background) override {
    ApplyBackgroundColor(background);
  }

  void AddChildWindow(NativeWindow* child) override {
    auto* native = static_cast<WindowMac*>(child);
    [window_ addChildWindow:native->window_
                    ordered:NSWindowAbove];
  }

  void SetTransparent(bool transparent) override {
    window_.opaque = !transparent;
    window_.backgroundColor =
        transparent ? NSColor.clearColor : NSColor.windowBackgroundColor;
  }

  void SetDecorated(bool decorated) override {
    if (decorated) {
      window_.styleMask |= NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                           NSWindowStyleMaskMiniaturizable;
    } else {
      window_.styleMask &= ~(NSWindowStyleMaskTitled |
                             NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable);
    }
  }

  void SetAcceptEvents(bool accept) override {
    [window_ setIgnoresMouseEvents:!accept];
  }

  void SetForwardMouse(bool forward) override {
    [window_ setAcceptsMouseMovedEvents:forward];
  }

  void SetFocusable(bool focusable) override {
    window_.focusable = focusable ? YES : NO;
  }

  void Focus() override { BringToFront(); }

  void Activate() override { BringToFront(); }

  void SetFullscreen(bool fullscreen) override {
    const bool is = (window_.styleMask & NSWindowStyleMaskFullScreen) != 0;
    if (is == fullscreen) {
      if (fullscreen_pending_ && !fullscreen) {
        // The window is on its way to the fullscreen, and the call takes the
        // ask back before the turn of the loop that ran it (1303).
        [NSObject cancelPreviousPerformRequestsWithTarget:window_
                                                 selector:@selector(toggleFullScreen:)
                                                   object:nil];
        fullscreen_pending_ = false;
      }
      return;
    }
    fullscreen_pending_ = false;
    [window_ toggleFullScreen:nil];
  }

  gfx::Rect GetWindowBoundsInScreen() const override {
    return ToScreenPoints(window_.frame);
  }

  gfx::Rect GetContentBoundsInScreen() const override {
    return ToScreenPoints([window_ contentRectForFrameRect:window_.frame]);
  }

  void SetContentBoundsInScreen(const gfx::Rect& bounds) override {
    // What the page sees starts at the top left of the content, and the
    // title bar, where there is one, goes above it.
    const NSRect content = ToWindowServer(bounds);
    const NSRect frame = [window_ frameRectForContentRect:content];
    const NSSize current = [window_ contentRectForFrameRect:window_.frame].size;
    if (bounds.width() == current.width &&
        bounds.height() == current.height) {
      // The content keeps its size: the window moves, and AppKit draws
      // nothing.
      [window_ setFrameOrigin:frame.origin];
      return;
    }
    [window_ setFrame:frame display:YES];
  }

  void MoveTo(const gfx::Point& origin) override {
    // A pure move keeps the content's size: the origin alone changes, and
    // AppKit redraws nothing.
    const NSSize size = [window_ contentRectForFrameRect:window_.frame].size;
    const NSRect content = ToWindowServer(gfx::Rect(
        origin, gfx::Size(static_cast<int>(size.width),
                          static_cast<int>(size.height))));
    const NSRect frame = [window_ frameRectForContentRect:content];
    [window_ setFrameOrigin:frame.origin];
  }

  void SetIgnoreMouse(bool ignore, bool forward) override {
    // The window hears no mouse. With `forward` it still hears the moves,
    // which is how an application finds where the pointer is again.
    SetAcceptEvents(!ignore);
    SetForwardMouse(forward);
  }

  void StartDrag() override {
    // macOS sets the content origin itself: `move` is the one (1304).
  }

  void Minimize() override { [window_ miniaturize:nil]; }

  void Maximize() override {
    if (!window_.isZoomed) {
      [window_ zoom:nil];
    }
  }

  void Restore() override {
    if (window_.isMiniaturized) {
      [window_ deminiaturize:nil];
    }
    if (window_.isZoomed) {
      [window_ zoom:nil];
    }
  }

  void SetResizable(bool resizable) override {
    const bool is = (window_.styleMask & NSWindowStyleMaskResizable) != 0;
    if (is == resizable) {
      return;
    }
    if (resizable) {
      window_.styleMask |= NSWindowStyleMaskResizable;
    } else {
      window_.styleMask &= ~NSWindowStyleMaskResizable;
    }
  }

  void SetOnTop(bool on_top) override {
    window_.level = on_top ? NSFloatingWindowLevel : NSNormalWindowLevel;
  }

  bool IsFocused() const override { return window_.isKeyWindow; }

  NativeWindowState GetState() const override {
    if (window_.styleMask & NSWindowStyleMaskFullScreen) {
      return NativeWindowState::kFullscreen;
    }
    if (window_.isMiniaturized) {
      return NativeWindowState::kMinimized;
    }
    if (window_.isZoomed) {
      return NativeWindowState::kMaximized;
    }
    return NativeWindowState::kNormal;
  }

 private:
  // Takes the window in front and makes it the key one, which `show`,
  // `focus` and `activate` all mean.
  void BringToFront() {
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }

  // The color under the page, from the packed RGBA of the ABI: the alpha
  // below the full one shows the desktop through the window, as the window
  // server makes it.
  void ApplyBackgroundColor(uint32_t background) {
    const CGFloat alpha = ((background >> 0) & 0xff) / 255.0;
    const CGFloat red = ((background >> 24) & 0xff) / 255.0;
    const CGFloat green = ((background >> 16) & 0xff) / 255.0;
    const CGFloat blue = ((background >> 8) & 0xff) / 255.0;
    window_.opaque = alpha >= 1.0 ? YES : NO;
    window_.backgroundColor = [NSColor colorWithSRGBRed:red
                                                  green:green
                                                   blue:blue
                                                  alpha:alpha];
  }

  // The window has closed.
  void Closed() { observer_->WindowClosed(); }

  // The window has left the fullscreen.
  void LeftFullscreen() { observer_->WindowLeftFullscreen(); }

  __strong Web0Window* window_ = nil;
  raw_ptr<Observer> observer_;
  // This window is one the count of `g_skip_taskbar` carries.
  bool skip_taskbar_ = false;
  // The first toggle to the fullscreen waits for the next turn of the loop.
  bool fullscreen_pending_ = false;
};

// static
std::unique_ptr<NativeWindow> NativeWindow::Create(
    gfx::NativeView view,
    const NativeWindowOptions& opt,
    std::u16string title,
    Observer* observer) {
  return base::WrapUnique(new WindowMac(view, opt, std::move(title), observer));
}

WindowCapabilities PlatformWindowCapabilities() {
  WindowCapabilities cap;
  // The window server sets the origin of a window, sends the mouse below,
  // and keeps the moves of it coming while it does. The tray and the jump
  // list of the Dock are not in this card.
  cap.tray = false;
  cap.drag = false;
  // A window can stand out of the Dock: the policy of the application
  // switches while it runs, and the count above puts it back (1304).
  cap.skip_taskbar = true;
  // An NSWindow shows, hides and changes its shape once it is up.
  cap.show_hide = true;
  cap.live_shape = true;
  return cap;
}

void SkipTaskbarAcquire() {
  // One taker more, the tray of 1305 among them: the same count the windows
  // of `skip_taskbar` carry.
  ++g_skip_taskbar;
  UpdateAppPolicy();
}

void SkipTaskbarRelease() {
  --g_skip_taskbar;
  UpdateAppPolicy();
}

bool OpenExternal(const GURL& url) {
  NSURL* ns_url = [NSURL URLWithString:base::SysUTF8ToNSString(url.spec())];
  return ns_url && [[NSWorkspace sharedWorkspace] openURL:ns_url];
}

bool NativeWindow::Observer::CloseAsk() {
  return true;
}
}  // namespace web0
