#ifndef WEB0_CLIENT_WINDOW_CREATE_H_
#define WEB0_CLIENT_WINDOW_CREATE_H_

#include <string>

#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"
#include "web0/client/cap.h"
#include "web0/include/web0_plugin.h"
#include "web0/client/window_kind.h"
#include "web0/platform/native_window.h"

namespace web0 {

class Window;
class WindowManager;

// The URL a new window of `trust` loads. An application window takes a path
// of the site of the app (AppPageUrl); a web window wants the absolute URL
// it names, and a relative path is no URL at all: the answer is invalid.
GURL WindowUrlOf(const std::string& text, WindowTrust trust);

// What a caller asks a new window for, the capabilities of the caller
// included: the host speaks for the application and holds everything, a page
// or a worker holds what its window holds. The fields behind `nav` came with
// 1303, and both callers of the check fill them: the startup script reads
// them out of an object of its own, a page out of the options of the ABI.
// The bits of WEB0_PL_WINCAP_* a platform table of capabilities answers to.
uint32_t CapBitsOf(const WindowCapabilities& cap);

struct WindowCreateAsk {
  GURL url;
  // The shape the caller switches, over the defaults of the config: the
  // shape bits below and the sizes land on this. The startup script and the
  // plugin calls fill nothing here and take the config as it is.
  NativeWindowOptions opt;
  WindowTrust trust = WindowTrust::kApp;
  // What a caller with the new window in hand may do with it.
  CapSet cap = kNoCap;
  NavPolicy nav = NavPolicy::kExternal;
  CapSet caller_cap = kNoCap;
  bool caller_is_host = false;
  // The content size the caller asked for. A side of 0 keeps the default of
  // the client.
  gfx::Size size;
  // The preset of the shape (1303), and the switches the caller wrote over
  // it, as the bits of WEB0_PL_SHAPE_*.
  int32_t mode = WEB0_PL_MODE_NORMAL;
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  // Out of the task bar, where the caller wrote the switch or the preset
  // asks for it.
  bool skip_taskbar = false;
  // The least and the most content size, where the caller named them. A side
  // of 0 keeps the default of the client, and a side of 0 in `max_size` is
  // the platform's limit (1303).
  gfx::Size min_size;
  gfx::Size max_size;
  // The content origin, where the ask wrote one; a window without one
  // centers itself.
  gfx::Point origin;
  bool origin_have = false;
  // Center where the ask wrote no origin.
  bool center = true;
  // The text of the title bar until the page has one of its own.
  std::u16string title;
  bool title_have = false;
  // The color the window shows under the page, packed 0xRRGGBBAA.
  uint32_t background = 0;
  bool background_have = false;
  // The window comes up on the screen, unless the caller asked to show it
  // itself, after `ready`.
  bool show = true;
  // The window the new one belongs above, 0 for none.
  int64_t parent = 0;
};

// Applies the rules of 1602 and 1303 and makes the window: a caller hands a
// window no more than it holds, and only a caller with `win:create` makes
// one; a web window is always ordinary; an application window loads the
// trusted origins alone, and only the site of the app gets a privileged
// shape; the preset expands into the shape bits, and a combination the
// platform cannot make is refused with the name of the switch and the reason,
// never quietly dropped. Null and `error` where the ask breaks one of them;
// `status` is WEB0_PL_OK on a window, WEB0_PL_ERR_NOT_ALLOWED for a rule of
// the policy, WEB0_PL_ERR_ARG for an ask the ABI does not name, and
// WEB0_PL_ERR_UNSUPPORTED where the platform has no window or shape to give.
Window* CreateWindowChecked(WindowManager* manager,
                            const WindowCreateAsk& ask,
                            std::string* error,
                            web0_pl_status_t* status);

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_CREATE_H_
