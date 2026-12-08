#include "web0/platform/native_window.h"

#import <Cocoa/Cocoa.h>

#include <utility>

#include "base/check.h"
#include "base/memory/ptr_util.h"

// The window of the platform. Its owner hears once that it has closed.
@interface Web0Window : NSWindow <NSWindowDelegate>
// Runs once, after the window has closed.
@property(nonatomic, copy) void (^onClose)(void);
@end

@implementation Web0Window {
  void (^_onClose)(void);
}

@synthesize onClose = _onClose;

// Once: the handler is taken out before it runs, so the close of a closed
// window, or its owner letting it go, tells nothing twice.
- (void)windowWillClose:(NSNotification*)notification {
  void (^onClose)(void) = self.onClose;
  self.onClose = nil;
  if (onClose) {
    onClose();
  }
}

@end

namespace web0 {

namespace {

// The first window, in points, until the client takes its size from its
// switches (0203).
constexpr CGFloat kWidth = 1024;
constexpr CGFloat kHeight = 768;

}  // namespace

// The window of macOS: an NSWindow around the native view of a WebContents.
// Objective-C++ keeps the count of the window here.
class WindowMac final : public NativeWindow {
 public:
  // A window on the screen with `view` in it.
  WindowMac(gfx::NativeView view, base::OnceClosure on_close)
      : on_close_(std::move(on_close)) {
    window_ = [[Web0Window alloc]
        initWithContentRect:NSMakeRect(0, 0, kWidth, kHeight)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    CHECK(window_);
    // The window is kept here: a closed one does not let go of itself
    // behind this object's back.
    window_.releasedWhenClosed = NO;
    window_.delegate = window_;
    window_.contentView = view.GetNativeNSView();
    window_.title = @"web0";
    [window_ center];
    window_.onClose = ^{
      Closed();
    };
    [window_ makeKeyAndOrderFront:nil];
  }

  WindowMac(const WindowMac&) = delete;
  WindowMac& operator=(const WindowMac&) = delete;

  ~WindowMac() override {
    // The owner lets the window go: nothing is told.
    window_.onClose = nil;
    [window_ close];
  }

  // NativeWindow:
  void Close() override {
    // Closed() runs from inside. The window lives on a local for the time
    // of the call, whoever lets go of what in there.
    Web0Window* window = window_;
    [window close];
  }

 private:
  // The window has closed.
  void Closed() { std::move(on_close_).Run(); }

  base::OnceClosure on_close_;
  __strong Web0Window* window_ = nil;
};

// static
std::unique_ptr<NativeWindow> NativeWindow::Create(gfx::NativeView view,
                                                    base::OnceClosure on_close) {
  return base::WrapUnique(new WindowMac(view, std::move(on_close)));
}

}  // namespace web0
