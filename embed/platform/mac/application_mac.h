#ifndef WEB0_PLATFORM_MAC_APPLICATION_MAC_H_
#define WEB0_PLATFORM_MAC_APPLICATION_MAC_H_

#include "base/functional/callback.h"

namespace web0 {

// Makes the NSApplication of the process the one of the client. Runs before
// anything else asks for NSApp: the class of the first one is the one to
// stay.
void RegisterApplication();

// What runs on the quit of the application. The process does not end under
// the hand of AppKit: the handler closes the windows, and the loop of the
// client ends by itself. An empty handler leaves the quit without an effect.
void SetQuitHandler(base::RepeatingClosure quit_handler);

// The handler of the quit, empty for none.
base::RepeatingClosure& QuitHandler();

// What runs when the system hands the application URLs (`open -a`, a deep
// link of LaunchServices): one call per URL, with the text of it, on the
// main thread. An empty handler leaves the URLs without an effect.
void SetOpenUrlHandler(
    base::RepeatingCallback<void(const std::string&)> open_url_handler);

// The handler of the URLs, empty for none.
base::RepeatingCallback<void(const std::string&)>& OpenUrlHandler();

}  // namespace web0

#endif  // WEB0_PLATFORM_MAC_APPLICATION_MAC_H_
