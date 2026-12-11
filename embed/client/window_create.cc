#include "web0/client/window_create.h"

#include <optional>
#include <string>

#include "url/origin.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/security.h"
#include "web0/client/site.h"
#include "web0/client/window.h"
#include "web0/client/window_mgr.h"

namespace web0 {

namespace {

// Whether a shape of the ask needs the site of the app itself: an origin the
// policy merely trusts for permissions is no overlay on what is below (1602).
bool IsPrivileged(const NativeWindowOptions& opt) {
  return opt.frameless || opt.transparent || opt.on_top || opt.fullscreen;
}

}  // namespace

GURL AppPageUrl(const std::string& text) {
  const GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  std::string path = text;
  if (path.empty()) {
    path = "/";
  } else if (path.front() != '/') {
    path.insert(0, "/");
  }
  GURL::Replacements replacements;
  replacements.SetPathStr(std::string_view(path));
  return GURL(kAppUrl).ReplaceComponents(replacements);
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
  if (ask.trust == WindowTrust::kWeb) {
    // A web window is always ordinary. A privileged shape asked for is
    // refused here rather than quietly dropped: the remote content never sits
    // in a transparent or always-on-top window (1602).
    if (IsPrivileged(ask.opt)) {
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
    if (IsPrivileged(ask.opt) && !Site::IsOrigin(origin)) {
      *status = WEB0_PL_ERR_NOT_ALLOWED;
      *error = "the origin " + origin.Serialize() +
               " may have a window, but not a frameless, transparent, "
               "on-top or fullscreen one";
      return nullptr;
    }
  }
  Window* window =
      manager->Create(ask.url, ask.opt, ask.trust, cap, ask.nav);
  if (!window) {
    *status = WEB0_PL_ERR_UNSUPPORTED;
    *error = "the window was refused";
  }
  return window;
}

}  // namespace web0
