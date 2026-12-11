#include "web0/client/window_create.h"

#include <optional>
#include <string>

#include "base/strings/utf_string_conversions.h"
#include "url/origin.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/security.h"
#include "web0/client/site.h"
#include "web0/client/window.h"
#include "web0/client/window_mgr.h"
#include "web0/plugin/host_service.h"

namespace web0 {

namespace {

// Whether a shape of the ask needs the site of the app itself: an origin the
// policy merely trusts for permissions is no overlay on what is below (1602).
bool IsPrivileged(const NativeWindowOptions& opt) {
  return opt.frameless || opt.transparent || opt.on_top || opt.fullscreen;
}

// The shape of a window the ask names, over the defaults of the config: the
// preset of the ask, and the switches the caller wrote over it. The
// decoration has two spellings, and the one the caller wrote last wins, so
// decorated is applied after frameless.
NativeWindowOptions ShapeOf(uint32_t shape,
                            uint32_t shape_have,
                            NativeWindowOptions opt) {
  const auto wrote = [shape_have](uint32_t bit) {
    return (shape_have & bit) != 0;
  };
  const auto set = [shape](uint32_t bit) { return (shape & bit) != 0; };
  if (wrote(WEB0_PL_SHAPE_FRAMELESS)) {
    opt.frameless = set(WEB0_PL_SHAPE_FRAMELESS);
  }
  if (wrote(WEB0_PL_SHAPE_DECORATED)) {
    opt.frameless = !set(WEB0_PL_SHAPE_DECORATED);
  }
  if (wrote(WEB0_PL_SHAPE_TRANSPARENT)) {
    opt.transparent = set(WEB0_PL_SHAPE_TRANSPARENT);
  }
  if (wrote(WEB0_PL_SHAPE_ON_TOP)) {
    opt.on_top = set(WEB0_PL_SHAPE_ON_TOP);
  }
  if (wrote(WEB0_PL_SHAPE_FULLSCREEN)) {
    opt.fullscreen = set(WEB0_PL_SHAPE_FULLSCREEN);
  }
  if (wrote(WEB0_PL_SHAPE_RESIZABLE)) {
    opt.resizable = set(WEB0_PL_SHAPE_RESIZABLE);
  }
  if (wrote(WEB0_PL_SHAPE_ACCEPT_EVENTS)) {
    opt.accept_events = set(WEB0_PL_SHAPE_ACCEPT_EVENTS);
  }
  if (wrote(WEB0_PL_SHAPE_FORWARD_MOUSE)) {
    opt.forward_mouse = set(WEB0_PL_SHAPE_FORWARD_MOUSE);
  }
  if (wrote(WEB0_PL_SHAPE_FOCUSABLE)) {
    opt.focusable = set(WEB0_PL_SHAPE_FOCUSABLE);
  }
  return opt;
}

}  // namespace

GURL AppPageUrl(const std::string& text) {
  const GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  // A relative path may carry a query and a fragment: the site serves files
  // by path, and the page reads the other two from the URL it was given.
  std::string path = text;
  std::string query;
  std::string ref;
  const size_t mark = path.find_first_of("?#");
  if (mark != std::string::npos) {
    if (path[mark] == '#') {
      ref = path.substr(mark + 1);
    } else {
      const size_t hash = path.find('#', mark);
      if (hash == std::string::npos) {
        query = path.substr(mark + 1);
      } else {
        query = path.substr(mark + 1, hash - mark - 1);
        ref = path.substr(hash + 1);
      }
    }
    path.resize(mark);
  }
  if (path.empty()) {
    path = "/";
  } else if (path.front() != '/') {
    path.insert(0, "/");
  }
  GURL::Replacements replacements;
  replacements.SetPathStr(std::string_view(path));
  if (!query.empty()) {
    replacements.SetQueryStr(std::string_view(query));
  }
  if (!ref.empty()) {
    replacements.SetRefStr(std::string_view(ref));
  }
  return GURL(kAppUrl).ReplaceComponents(replacements);
}

uint32_t CapBitsOf(const WindowCapabilities& cap) {
  uint32_t bits = 0;
  const auto give = [&bits](bool on, uint32_t bit) {
    if (on) {
      bits |= bit;
    }
  };
  give(cap.multi_window, WEB0_PL_WINCAP_MULTI_WINDOW);
  give(cap.frameless, WEB0_PL_WINCAP_FRAMELESS);
  give(cap.transparent, WEB0_PL_WINCAP_TRANSPARENT);
  give(cap.on_top, WEB0_PL_WINCAP_ON_TOP);
  give(cap.skip_taskbar, WEB0_PL_WINCAP_SKIP_TASKBAR);
  give(cap.ignore_mouse, WEB0_PL_WINCAP_IGNORE_MOUSE);
  give(cap.forward_mouse, WEB0_PL_WINCAP_FORWARD_MOUSE);
  give(cap.move, WEB0_PL_WINCAP_MOVE);
  give(cap.drag, WEB0_PL_WINCAP_DRAG);
  give(cap.tray, WEB0_PL_WINCAP_TRAY);
  give(cap.show_hide, WEB0_PL_WINCAP_SHOW_HIDE);
  give(cap.live_shape, WEB0_PL_WINCAP_LIVE_SHAPE);
  return bits;
}

Window* CreateWindowChecked(WindowManager* manager,
                            const WindowCreateAsk& ask,
                            std::string* error,
                            web0_pl_status_t* status) {
  *status = WEB0_PL_OK;
  // A caller hands a new window no more than it holds, and only a caller with
  // `win:create` makes one at all (1602).
  CapSet cap = ask.cap;
  if (!ask.caller_is_host) {
    const std::optional<CapSet> create = CapOfName("win:create");
    if (!create || !HasCap(ask.caller_cap, *create)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "the caller may not create a window";
      return nullptr;
    }
  }
  if (ask.trust == WindowTrust::kWeb) {
    cap = kNoCap;
  }
  if (!IsSubsetOf(cap, ask.caller_cap)) {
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
  *status = ExpandWindowMode(ask.mode, &preset_shape, &preset_have,
                             &preset_skip_taskbar);
  if (*status != WEB0_PL_OK) {
    *error = "the mode of the window is not one the client names";
    return nullptr;
  }
  const uint32_t shape =
      (preset_shape & ~ask.shape_have) | (ask.shape & ask.shape_have);
  const uint32_t shape_have = preset_have | ask.shape_have;
  // The defaults of the config, and over them the shape bits and the sizes
  // of the ask: both callers of the check start from the same client.
  NativeWindowOptions opt = ShapeOf(shape, shape_have, GetConfig().window);
  if (ask.min_size.width() > 0 || ask.min_size.height() > 0) {
    opt.min_size = gfx::Size(
        ask.min_size.width() > 0 ? ask.min_size.width() : opt.min_size.width(),
        ask.min_size.height() > 0 ? ask.min_size.height()
                                  : opt.min_size.height());
  }
  opt.max_size = ask.max_size;
  if (ask.size.width() > 0) {
    opt.size.set_width(ask.size.width());
  }
  if (ask.size.height() > 0) {
    opt.size.set_height(ask.size.height());
  }
  opt.origin = ask.origin;
  opt.origin_have = ask.origin_have;
  opt.center = !ask.origin_have && ask.center;
  opt.title = ask.title;
  opt.title_have = ask.title_have;
  opt.background = ask.background;
  opt.background_have = ask.background_have;
  opt.show = ask.show;
  opt.parent = ask.parent;
  // The task bar is a capability of the platform of its own: a preset or a
  // switch that asks out of it is refused where there is none to stay out of.
  // Where there is one, the bit lands on the options of the window (1304):
  // the native layer counts the windows that are out and moves the whole
  // application with them.
  const bool skip_taskbar = ask.skip_taskbar || preset_skip_taskbar;
  *status = SkipTaskbarStatus(CapBitsOf(manager->capabilities()), skip_taskbar);
  if (*status != WEB0_PL_OK) {
    *error =
        "the platform cannot keep a window out of the task bar "
        "(skip_taskbar)";
    return nullptr;
  }
  opt.skip_taskbar = skip_taskbar;
  // The bits a window comes up with are ones this ABI names, and ones the
  // platform can make.
  *status = ShapeBitsStatus(CapBitsOf(manager->capabilities()), shape, shape_have,
                            /*runtime=*/false);
  if (*status != WEB0_PL_OK) {
    *error = *status == WEB0_PL_ERR_ARG
                 ? "the window asks for a switch the client does not name"
                 : "the platform cannot make the shape the window asks for";
    return nullptr;
  }
  if (ask.trust == WindowTrust::kWeb) {
    // A web window is always ordinary. A privileged shape asked for is
    // refused here rather than quietly dropped: the remote content never sits
    // in a transparent or always-on-top window (1602).
    if (IsPrivileged(opt)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error =
          "a web window is ordinary: it is not frameless, transparent, on "
          "top or fullscreen";
      return nullptr;
    }
  } else {
    // An application window loads only the trusted origins: the site itself,
    // or a page a rule of the policy is about.
    const url::Origin origin = url::Origin::Create(ask.url);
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
  Window* window = manager->Create(ask.url, opt, ask.trust, cap, ask.nav);
  if (!window) {
    *status = WEB0_PL_ERR_UNSUPPORTED;
    *error = "the window was refused";
  }
  return window;
}

}  // namespace web0
