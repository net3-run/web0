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
@end

@implementation Web0Window {
  void (^_onClose)(void);
  void (^_onLeaveFullscreen)(void);
  void (^_onZoom)(NSInteger);
}

@synthesize onClose = _onClose;
@synthesize onLeaveFullscreen = _onLeaveFullscreen;
@synthesize onZoom = _onZoom;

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

@end

namespace web0 {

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
    const NSUInteger style =
        opt.frameless
            ? NSWindowStyleMaskBorderless
            : (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
               NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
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

  void SetTitle(const std::u16string& title) override {
    window_.title = base::SysUTF16ToNSString(title);
  }

  void Activate() override {
    // The page is focused by the caller. The window is the key one, and the
    // application the active one: without the second, focus does not move
    // between the windows.
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }

  void SetFullscreen(bool fullscreen) override {
    const bool is = (window_.styleMask & NSWindowStyleMaskFullScreen) != 0;
    if (is != fullscreen) {
      [window_ toggleFullScreen:nil];
    }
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

}  // namespace web0
