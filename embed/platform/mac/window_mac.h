#ifndef WEB0_PLATFORM_MAC_WINDOW_MAC_H_
#define WEB0_PLATFORM_MAC_WINDOW_MAC_H_

#import <Cocoa/Cocoa.h>

#include "base/memory/raw_ptr.h"

namespace web0 {
class WindowMac;
}

// The window of macOS: an NSWindow around the native view of a page, which
// is its own delegate. The window tells its owner what happens to it, and
// names no owner once it is let go of.
@interface Web0Window : NSWindow <NSWindowDelegate> {
 @private
  raw_ptr<web0::WindowMac> _owner;
  // The window takes the keyboard focus; YES until the owner says no.
  BOOL _focusable;
}

// What the item of ⌘W comes to, down the responder chain of the key window.
// It does what performClose: does, for a window without a close box as well:
// a frameless one has none, and performClose: leaves that alone.
- (void)closeFromMenu:(id)sender;

// What the items of the View menu for a page come to, down the same chain.
- (void)actualSizeInPage:(id)sender;
- (void)zoomInPage:(id)sender;
- (void)zoomOutInPage:(id)sender;

// Whether the window takes the keyboard focus. A window that does not stays
// out of the key chain of the system (1303). YES until the owner says no.
@property(nonatomic, readonly, assign) BOOL focusable;

// Lets the owner say whether the window takes the keyboard focus.
- (void)setFocusable:(BOOL)focusable;

// The owner of the window, which hears of its close, its fullscreen, its zoom
// and its moves. Nil once the owner lets the window go: nothing is told then.
- (void)setOwner:(web0::WindowMac*)owner;

@end

#endif  // WEB0_PLATFORM_MAC_WINDOW_MAC_H_
