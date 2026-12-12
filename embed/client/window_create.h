#ifndef WEB0_CLIENT_WINDOW_CREATE_H_
#define WEB0_CLIENT_WINDOW_CREATE_H_

#include <string>

#include "web0/include/web0_plugin.h"
#include "web0/plugin/window_op.h"

namespace web0 {

class Window;
class WindowManager;

// Applies the rules of 1602 and 1303 and makes the window from the one ask of
// the operation: a caller hands a window no more than it holds, and only a
// caller with `win:create` makes one; a web window is always ordinary; an
// application window loads the trusted origins alone, and only the site of the
// app gets a privileged shape; the preset expands into the shape bits, and a
// combination the platform cannot make is refused, with the name of the
// switch and the reason, never quietly dropped. Null and `error` where the ask
// breaks one of them; `status` is WEB0_PL_OK on a window,
// WEB0_PL_ERR_NOT_ALLOWED for a rule of the policy, WEB0_PL_ERR_ARG for an ask
// the ABI does not name, and WEB0_PL_ERR_UNSUPPORTED where the platform has no
// window or shape to give.
Window* CreateWindowChecked(WindowManager* manager,
                            const WindowOp& op,
                            std::string* error,
                            web0_pl_status_t* status);

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_CREATE_H_
