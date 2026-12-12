#include "web0/client/window_create.h"

#include <optional>
#include <string>

#include "base/strings/utf_string_conversions.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "web0/client/app_url.h"
#include "web0/client/config.h"
#include "web0/client/security.h"
#include "web0/client/site.h"
#include "web0/client/window.h"
#include "web0/client/window_kind.h"
#include "web0/client/window_mgr.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/window_shape.h"

namespace web0 {

namespace {

// Whether a shape of the ask needs the site of the app itself: an origin the
// policy merely trusts for permissions is no overlay on what is below (1602).
bool IsPrivileged(const NativeWindowOptions& opt) {
  return opt.frameless || opt.transparent || opt.on_top || opt.fullscreen;
}

}  // namespace

Window* CreateWindowChecked(WindowManager* manager,
                            const WindowOp& op,
                            std::string* error,
                            web0_pl_status_t* status) {
  *status = WEB0_PL_OK;
  const std::optional<WindowTrust> trust = TrustOfAbi(op.trust);
  const std::optional<NavPolicy> nav = NavOfAbi(op.nav);
  if (!trust || !nav) {
    *status = WEB0_PL_ERR_ARG;
    *error = "the kind of the window is not one the client names";
    return nullptr;
  }
  const GURL url = WindowUrlOf(op.url, *trust);
  if (!url.is_valid()) {
    *status = WEB0_PL_ERR_ARG;
    *error = *trust == WindowTrust::kWeb
                 ? "a web window wants an absolute url"
                 : "the url of the window is not valid";
    return nullptr;
  }
  // A caller hands a new window no more than it holds, and only a caller with
  // `win:create` makes one at all (1602).
  CapSet cap = op.cap;
  if (!op.caller_is_host) {
    const std::optional<CapSet> create = CapOfName("win:create");
    if (!create || !HasCap(op.caller_cap, *create)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "the caller may not create a window";
      return nullptr;
    }
  }
  if (*trust == WindowTrust::kWeb) {
    cap = kNoCap;
  }
  if (!IsSubsetOf(cap, op.caller_cap)) {
    *status = WEB0_PL_ERR_NOT_ALLOWED;
    *error = "the window asks for capabilities the caller does not hold";
    return nullptr;
  }
  // The preset of the ask expands into the shape bits, and the switches the
  // caller wrote override the bits of the preset, bit by bit (1303). What is
  // left must be a shape this ABI names and this platform can make.
  uint32_t preset_shape = 0;
  uint32_t preset_have = 0;
  bool preset_skip_taskbar = false;
  *status = ExpandWindowMode(op.mode, &preset_shape, &preset_have,
                             &preset_skip_taskbar);
  if (*status != WEB0_PL_OK) {
    *error = "the mode of the window is not one the client names";
    return nullptr;
  }
  const uint32_t shape =
      (preset_shape & ~op.shape_have) | (op.shape & op.shape_have);
  const uint32_t shape_have = preset_have | op.shape_have;
  // The defaults of the config, and over them the shape bits and the sizes
  // of the ask: both callers of the check start from the same client.
  NativeWindowOptions opt = ShapeOf(shape, shape_have, GetConfig().window);
  if (op.limit.x > 0 || op.limit.y > 0) {
    opt.min_size = gfx::Size(
        op.limit.x > 0 ? op.limit.x : opt.min_size.width(),
        op.limit.y > 0 ? op.limit.y : opt.min_size.height());
  }
  opt.max_size = gfx::Size(op.limit.width, op.limit.height);
  if (op.bounds.width > 0) {
    opt.size.set_width(op.bounds.width);
  }
  if (op.bounds.height > 0) {
    opt.size.set_height(op.bounds.height);
  }
  opt.origin = gfx::Point(op.origin.x, op.origin.y);
  opt.origin_have = op.origin_have;
  opt.center = !op.origin_have && op.center;
  opt.title = base::UTF8ToUTF16(op.window_title);
  opt.title_have = !op.window_title.empty();
  opt.background = op.background;
  opt.background_have = op.background_have;
  opt.show = op.show;
  opt.parent = op.parent;
  // The task bar is a capability of the platform of its own: a preset or a
  // switch that asks out of it is refused where there is none to stay out of.
  // Where there is one, the bit lands on the options of the window (1304):
  // the native layer counts the windows that are out and moves the whole
  // application with them.
  const bool skip_taskbar = op.skip_taskbar || preset_skip_taskbar;
  const uint32_t cap_bits = PlatformCapBits(manager->capabilities());
  *status = SkipTaskbarStatus(cap_bits, skip_taskbar);
  if (*status != WEB0_PL_OK) {
    *error =
        "the platform cannot keep a window out of the task bar "
        "(skip_taskbar)";
    return nullptr;
  }
  opt.skip_taskbar = skip_taskbar;
  // The bits a window comes up with are ones this ABI names, and ones the
  // platform can make.
  *status = ShapeBitsStatus(cap_bits, shape, shape_have, /*runtime=*/false);
  if (*status != WEB0_PL_OK) {
    *error = *status == WEB0_PL_ERR_ARG
                 ? "the window asks for a switch the client does not name"
                 : "the platform cannot make the shape the window asks for";
    return nullptr;
  }
  if (*trust == WindowTrust::kWeb) {
    // A web window is always ordinary. A privileged shape asked for is
    // refused here rather than quietly dropped: the remote content never sits
    // in a transparent or always-on-top window (1602), and it belongs above
    // no window of the app (1303).
    if (IsPrivileged(opt)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error =
          "a web window is ordinary: it is not frameless, transparent, on "
          "top or fullscreen";
      return nullptr;
    }
    if (op.parent != 0) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "a web window belongs to no other window";
      return nullptr;
    }
  } else {
    // An application window loads only the trusted origins: the site itself,
    // or a page a rule of the policy is about.
    const url::Origin origin = url::Origin::Create(url);
    if (!IsTrustedOrigin(origin)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "the origin " + origin.Serialize() +
               " is not a source of the app (allow it first)";
      return nullptr;
    }
    if (IsPrivileged(opt) && !Site::IsOrigin(origin)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "the origin " + origin.Serialize() +
               " may have a window, but not a frameless, transparent, "
               "on-top or fullscreen one";
      return nullptr;
    }
  }
  Window* window = manager->Create(url, opt, *trust, cap, *nav);
  if (!window) {
    *status = WEB0_PL_ERR_UNSUPPORTED;
    *error = "the window was refused";
  }
  return window;
}

}  // namespace web0
