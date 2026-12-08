#ifndef WEB0_PLATFORM_MAC_WINDOW_MAC_H_
#define WEB0_PLATFORM_MAC_WINDOW_MAC_H_

#import <Cocoa/Cocoa.h>

// The window of macOS: an NSWindow around the native view of a page, which
// is its own delegate.
@interface Web0Window : NSWindow <NSWindowDelegate>

// What the item of ⌘W comes to, down the responder chain of the key window.
// It does what performClose: does, for a window without a close box as well:
// a frameless one has none, and performClose: leaves that alone.
- (void)closeFromMenu:(id)sender;

@end

#endif  // WEB0_PLATFORM_MAC_WINDOW_MAC_H_
