#ifndef WEB0_CLIENT_WINDOW_CREATE_H_
#define WEB0_CLIENT_WINDOW_CREATE_H_

#include <string>

#include "url/gurl.h"
#include "web0/client/cap.h"
#include "web0/include/web0_plugin.h"
#include "web0/client/window_kind.h"
#include "web0/platform/native_window.h"

namespace web0 {

class Window;
class WindowManager;

// The URL a caller names: a URL as it stands, else a path of the site of the
// app. The empty string is the root of the site.
GURL AppPageUrl(const std::string& text);

// What a caller asks a new window for, the capabilities of the caller
// included: the host speaks for the application and holds everything, a page
// or a worker holds what its window holds.
struct WindowCreateAsk {
  GURL url;
  NativeWindowOptions opt;
  WindowTrust trust = WindowTrust::kApp;
  // What a caller with the new window in hand may do with it.
  CapSet cap = kNoCap;
  NavPolicy nav = NavPolicy::kExternal;
  CapSet caller_cap = kNoCap;
  bool caller_is_host = false;
};

// Applies the rules of 1602 and makes the window: a caller hands a window no
// more than it holds, and only a caller with `win:create` makes one; a web
// window is always ordinary; an application window loads the trusted origins
// alone, and only the site of the app gets a privileged shape. Null and
// `error` where the ask breaks one of them; `status` is WEB0_PL_OK on a window,
// WEB0_PL_ERR_NOT_ALLOWED for a rule of the policy, and
// WEB0_PL_ERR_UNSUPPORTED where the platform has no window to give.
Window* CreateWindowChecked(WindowManager* manager,
                            const WindowCreateAsk& ask,
                            std::string* error,
                            web0_pl_status_t* status);

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_CREATE_H_
