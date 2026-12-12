#ifndef WEB0_PLATFORM_MAC_MENU_MAC_H_
#define WEB0_PLATFORM_MAC_MENU_MAC_H_

namespace web0 {

// The menu bar of the application, in code: the application, File, Edit and
// Window. The shortcuts are the key equivalents of its items, so ⌘Q, ⌘W and
// the rest reach the pages only through the menu bar.
void BuildMainMenu();

}  // namespace web0

#endif  // WEB0_PLATFORM_MAC_MENU_MAC_H_
