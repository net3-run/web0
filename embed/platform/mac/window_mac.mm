#import "web0/platform/mac/window_mac.h"

#import <Cocoa/Cocoa.h>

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
@end

@implementation Web0Window {
  void (^_onClose)(void);
  void (^_onLeaveFullscreen)(void);
  void (^_onZoom)(NSInteger);
  void (^_onEvent)(NSInteger);
}

@synthesize onClose = _onClose;
@synthesize onLeaveFullscreen = _onLeaveFullscreen;
@synthesize onZoom = _onZoom;
@synthesize onEvent = _onEvent;

// The close box and closeFromMenu: come here first. YES, and the window goes:
// windowWillClose: is next.
- (BOOL)windowShouldClose:(id)sender {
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
// without one takes none.
- (BOOL)canBecomeKeyWindow {
  return YES;
}

- (BOOL)canBecomeMainWindow {
  return YES;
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
CGFloat ScreenTop() {
  NSScreen* screen = [NSScreen screens].firstObject;
  return screen ? NSHeight(screen.frame) : 0;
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
    // The desktop shows through where the page paints nothing.
    if (opt.transparent) {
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
    [window_ center];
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
    [window_ makeKeyAndOrderFront:nil];
    if (opt.fullscreen) {
      // A window goes to the fullscreen once it is on screen: the toggle is
      // for the turn of the loop after this one.
      [window_ performSelector:@selector(toggleFullScreen:)
                    withObject:nil
                    afterDelay:0];
    }
  }

  WindowMac(const WindowMac&) = delete;
  WindowMac& operator=(const WindowMac&) = delete;

  ~WindowMac() override {
    // The owner lets the window go: nothing is told.
    window_.onClose = nil;
    window_.onLeaveFullscreen = nil;
    window_.onZoom = nil;
    window_.onEvent = nil;
    [NSObject cancelPreviousPerformRequestsWithTarget:window_];
    [window_ close];
  }

  // NativeWindow:
  void Close() override {
    // Closed() runs from inside. The window lives on a local for the time
    // of the call, whoever lets go of what in there.
    Web0Window* window = window_;
    [window close];
  }

  void Show() override {
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }

  void Hide() override { [window_ orderOut:nil]; }

  void SetTitle(const std::u16string& title) override {
    window_.title = base::SysUTF16ToNSString(title);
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

  void Focus() override {
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }

  void Activate() override { Focus(); }

  void SetFullscreen(bool fullscreen) override {
    const bool is = (window_.styleMask & NSWindowStyleMaskFullScreen) != 0;
    if (is != fullscreen) {
      [window_ toggleFullScreen:nil];
    }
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
    [window_ setFrame:[window_ frameRectForContentRect:content] display:YES];
  }

  void MoveTo(const gfx::Point& origin) override {
    const gfx::Rect content = GetContentBoundsInScreen();
    SetContentBoundsInScreen(gfx::Rect(origin, content.size()));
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
  // The window has closed.
  void Closed() { observer_->WindowClosed(); }

  // The window has left the fullscreen.
  void LeftFullscreen() { observer_->WindowLeftFullscreen(); }

  __strong Web0Window* window_ = nil;
  raw_ptr<Observer> observer_;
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
  // list of the Dock are not in this card; neither is a window out of it.
  cap.tray = false;
  cap.skip_taskbar = false;
  cap.drag = false;
  // An NSWindow shows, hides and changes its shape once it is up.
  cap.show_hide = true;
  cap.live_shape = true;
  return cap;
}

bool OpenExternal(const GURL& url) {
  NSURL* ns_url = [NSURL URLWithString:base::SysUTF8ToNSString(url.spec())];
  return ns_url && [[NSWorkspace sharedWorkspace] openURL:ns_url];
}

}  // namespace web0
