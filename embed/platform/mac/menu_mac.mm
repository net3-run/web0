#import "web0/platform/mac/menu_mac.h"

#import <Cocoa/Cocoa.h>

#include "base/strings/sys_string_conversions.h"
#include "components/input/native_web_keyboard_event.h"
#include "web0/client/config.h"
#import "web0/platform/mac/window_mac.h"
#include "web0/platform/native_window.h"

namespace web0 {

namespace {

// An item of a menu, with its shortcut where it has one. A key equivalent
// goes with ⌘ unless the item says otherwise.
NSMenuItem* Item(NSString* title, SEL action, NSString* key) {
  return [[NSMenuItem alloc] initWithTitle:title
                                    action:action
                             keyEquivalent:key];
}

// A menu under an item of the menu bar.
NSMenuItem* Entry(NSMenu* menu) {
  NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:@""
                                                action:nil
                                         keyEquivalent:@""];
  item.submenu = menu;
  return item;
}

NSMenu* AppMenu(NSString* name) {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:name];
  [menu addItem:Item([@"Hide " stringByAppendingString:name], @selector(hide:),
                     @"h")];
  NSMenuItem* hide_others =
      Item(@"Hide Others", @selector(hideOtherApplications:), @"h");
  hide_others.keyEquivalentModifierMask =
      NSEventModifierFlagOption | NSEventModifierFlagCommand;
  [menu addItem:hide_others];
  [menu addItem:Item(@"Show All", @selector(unhideAllApplications:), @"")];
  [menu addItem:[NSMenuItem separatorItem]];
  // ⌘Q is terminate: it comes to applicationShouldTerminate:, and the client
  // ends its loop from there (0202).
  [menu addItem:Item([@"Quit " stringByAppendingString:name],
                     @selector(terminate:), @"q")];
  return menu;
}

NSMenu* FileMenu() {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@"File"];
  // ⌘W goes down the responder chain of the key window, which asks its
  // delegate and closes. The action is not performClose:, which wants a close
  // box: a frameless window has none.
  [menu addItem:Item(@"Close Window", @selector(closeFromMenu:), @"w")];
  return menu;
}

// The keys of the editing are seen to by the page itself. The items are for
// the hand that goes to the menu.
NSMenu* EditMenu() {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@"Edit"];
  [menu addItem:Item(@"Undo", @selector(undo:), @"z")];
  [menu addItem:Item(@"Redo", @selector(redo:), @"Z")];
  [menu addItem:[NSMenuItem separatorItem]];
  [menu addItem:Item(@"Cut", @selector(cut:), @"x")];
  [menu addItem:Item(@"Copy", @selector(copy:), @"c")];
  [menu addItem:Item(@"Paste", @selector(paste:), @"v")];
  [menu addItem:[NSMenuItem separatorItem]];
  [menu addItem:Item(@"Select All", @selector(selectAll:), @"a")];
  return menu;
}

// The zoom of the page. ⌘+ is zoom in, and ⌘= gets there too: on a keyboard
// of the United States the one is the other with shift.
NSMenu* ViewMenu() {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@"View"];
  [menu addItem:Item(@"Actual Size", @selector(actualSizeInPage:), @"0")];
  [menu addItem:Item(@"Zoom In", @selector(zoomInPage:), @"+")];
  NSMenuItem* zoom_in_by_equal = Item(@"Zoom In", @selector(zoomInPage:), @"=");
  // In the menu for the sake of its key: the list does not name it twice.
  zoom_in_by_equal.hidden = YES;
  [menu addItem:zoom_in_by_equal];
  [menu addItem:Item(@"Zoom Out", @selector(zoomOutInPage:), @"-")];
  return menu;
}

NSMenu* WindowMenu() {
  NSMenu* menu = [[NSMenu alloc] initWithTitle:@"Window"];
  [menu addItem:Item(@"Minimize", @selector(performMiniaturize:), @"m")];
  [menu addItem:Item(@"Zoom", @selector(performZoom:), @"")];
  [menu addItem:Item(@"Bring All to Front", @selector(arrangeInFront:), @"")];
  return menu;
}

}  // namespace

void BuildMainMenu() {
  NSArray<NSMenu*>* menu_li = @[
    AppMenu(base::SysUTF8ToNSString(GetConfig().name)), FileMenu(), EditMenu(),
    ViewMenu(), WindowMenu()
  ];
  NSMenu* main = [[NSMenu alloc] initWithTitle:@""];
  for (NSMenu* menu in menu_li) {
    [main addItem:Entry(menu)];
  }
  NSApp.mainMenu = main;
  NSApp.windowsMenu = menu_li.lastObject;
}

bool HandleUnhandledKey(const input::NativeWebKeyboardEvent& event) {
  // The page left the key alone: the menus get their chance at it.
  NSEvent* ns_event = event.os_event.Get();
  if (ns_event.type != NSEventTypeKeyDown) {
    return false;
  }
  return [NSApp.mainMenu performKeyEquivalent:ns_event];
}

}  // namespace web0
