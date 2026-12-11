#ifndef WEB0_CLIENT_HOST_WINDOW_OPEN_H_
#define WEB0_CLIENT_HOST_WINDOW_OPEN_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "ui/gfx/geometry/size.h"
#include "web0/client/cap.h"
#include "web0/client/window_kind.h"

namespace web0::host {

// What a startup script asks for with `open` of `web0:window`. A side or a switch
// it does not name is the default of the client (the command line switches).
struct OpenWindowOptions {
  std::string url;
  std::optional<gfx::Size> size;
  std::optional<bool> frameless;
  std::optional<bool> transparent;
  std::optional<bool> on_top;
  std::optional<bool> fullscreen;
  // An application window (the default), which may have a privileged shape
  // and loads only the trusted origins, or a web window, which is always
  // ordinary and holds no capability (1602).
  WindowTrust trust = WindowTrust::kApp;
  // What a caller with the window in hand may do with it. A list not written
  // is the default of the trust: `win:read` and `win:write` for an
  // application page, nothing for a web window. An empty list is a window
  // that may do nothing.
  std::optional<std::vector<std::string>> cap_li;
  // Where a top level navigation that leaves the trusted origins goes.
  NavPolicy nav = NavPolicy::kExternal;
  // The capabilities of the caller, filled by the host from the identity of
  // the context the call came from (1302). The JS side has no field for it.
  // A window gets no more than its caller holds.
  CapSet caller_cap = kNoCap;
  // The startup script speaks for the application: it holds every
  // capability, and it is not a page.
  bool caller_is_host = false;
};

// The window made, or why there is none. `id` is 0 where there is an error.
struct OpenWindowResult {
  int64_t id = 0;
  std::string error;
};

using OpenWindowCallback = base::OnceCallback<void(OpenWindowResult)>;

// Called on the host thread; the callback runs on the host thread too, which
// is where the Promise of the script is resolved. The UI thread makes the
// window in between.
using OpenWindowFn = base::RepeatingCallback<void(const OpenWindowOptions&,
                                                  OpenWindowCallback)>;

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_WINDOW_OPEN_H_
