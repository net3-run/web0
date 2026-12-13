#include "web0/client/security.h"

#include <memory>

#include "base/logging.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"
#include "web0/client/browser_main_parts.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
#include "web0/client/site.h"
#include "web0/client/window.h"
#include "web0/client/window_mgr.h"
#include "web0/platform/native_window.h"

namespace web0 {

namespace {

// What a top level navigation of a window may do: an application window that
// leaves the trusted origins follows its nav policy, and so does a web window
// whose main frame names the app site. A page of the web may not turn itself
// into the app and run with its implicit origin.
class AppNavigationThrottle : public content::NavigationThrottle {
 public:
  explicit AppNavigationThrottle(content::NavigationThrottleRegistry& registry)
      : content::NavigationThrottle(registry) {}

  AppNavigationThrottle(const AppNavigationThrottle&) = delete;
  AppNavigationThrottle& operator=(const AppNavigationThrottle&) = delete;
  ~AppNavigationThrottle() override = default;

  // content::NavigationThrottle:
  const char* GetNameForLogging() override {
    return "Web0AppNavigationThrottle";
  }
  ThrottleCheckResult WillStartRequest() override { return Check(); }
  ThrottleCheckResult WillRedirectRequest() override { return Check(); }

 private:
  ThrottleCheckResult Check() {
    content::NavigationHandle* handle = navigation_handle();
    if (!handle || !handle->IsInMainFrame()) {
      // A frame inside the page is not a navigation of the window: a source
      // outside the policy is shown, with nothing injected into it (1602).
      return PROCEED;
    }
    WindowManager* windows = BrowserMainParts::WindowTable();
    if (!windows) {
      LOG(WARNING) << "web0: a navigation of a window that is not there: "
                   << navigation_handle()->GetURL().possibly_invalid_spec();
      return CANCEL;
    }
    Window* window = windows->FindByContents(handle->GetWebContents());
    if (!window) {
      // A top level navigation of a WebContents the client does not show is
      // not one of ours: it goes nowhere, rather than anywhere.
      LOG(WARNING) << "web0: a navigation of a page that is not a window: "
                   << navigation_handle()->GetURL().possibly_invalid_spec();
      return CANCEL;
    }
    if (window->trust() == WindowTrust::kWeb) {
      const GURL& url = handle->GetURL();
      // A web window loads any URL but one of the app site: the implicit
      // origin of `app://localhost` is not a place a page of the web may
      // navigate to. The policy of the window decides, as it does for an
      // application window that leaves the app.
      if (!Site::IsOrigin(url::Origin::Create(url))) {
        return PROCEED;
      }
      return Leave(window, url);
    }
    const GURL& url = handle->GetURL();
    if (IsTrustedUrl(url)) {
      return PROCEED;
    }
    // A navigation inside the page is not a navigation of the window: a
    // fragment, or a history entry of the same document.
    if (handle->IsSameDocument()) {
      return PROCEED;
    }
    // The blank page a window starts on, and the page the client itself
    // shows in place of a load that did not come, carry no origin: the
    // policy is about where the page may go, not about what the client puts
    // in its place. The error page is let through by its URL alone, so that
    // a page of the app cannot turn a `data:` URL into its own content. A
    // blank page a document of another origin opened is not the client's.
    if (url == window->error_page()) {
      return PROCEED;
    }
    if (url.IsAboutBlank()) {
      const std::optional<url::Origin>& initiator = handle->GetInitiatorOrigin();
      if (!initiator || IsTrustedOrigin(*initiator)) {
        return PROCEED;
      }
    }
    return Leave(window, url);
  }

  // What the window does with the URL: the policy its script wrote decides.
  ThrottleCheckResult Leave(const Window* window, const GURL& url) {
    switch (window->nav()) {
      case NavPolicy::kAllow:
        LOG(WARNING) << "web0: window " << window->id() << " goes to "
                     << url.possibly_invalid_spec()
                     << ", outside the app, and nav allows it";
        return PROCEED;
      case NavPolicy::kDeny:
        LOG(INFO) << "web0: window " << window->id() << " may not go to "
                  << url.possibly_invalid_spec();
        return CANCEL;
      case NavPolicy::kExternal:
        LOG(INFO) << "web0: window " << window->id() << " leaves the app for "
                  << url.possibly_invalid_spec();
        // One hand-off per navigation: a redirect chain is one way out, not
        // one window per step.
        if (!handed_off_) {
          handed_off_ = true;
          if (IsHandOffUrl(url) && !OpenInSystemBrowser(url)) {
            LOG(WARNING) << "web0: the system browser did not take "
                         << url.possibly_invalid_spec();
          }
        }
        return CANCEL;
    }
    return CANCEL;
  }

  // Whether this navigation has already handed a URL to the system.
  bool handed_off_ = false;
};

}  // namespace

bool IsTrustedOrigin(const url::Origin& origin) {
  if (origin.opaque()) {
    // `data:`, `file:` and a frame in a sandbox are nobody's: no rule is
    // about them.
    return false;
  }
  if (Site::IsOrigin(origin)) {
    return true;
  }
  const std::shared_ptr<const Policy> policy = PolicySnapshot();
  return policy && policy->Trusted(origin);
}

bool IsTrustedUrl(const GURL& url) {
  return url.is_valid() && IsTrustedOrigin(url::Origin::Create(url));
}

bool IsHandOffUrl(const GURL& url) {
  return url.SchemeIsHTTPOrHTTPS() || url.SchemeIs("mailto") ||
         url.SchemeIs("tel");
}

bool OpenInSystemBrowser(const GURL& url) {
  if (GetConfig().test) {
    // The test mode has no browser to hand a URL to, and no one to close it:
    // the log is the observation the tests assert on.
    LOG(INFO) << "web0: test: " << url.possibly_invalid_spec()
              << " would go to the browser of the system";
    return true;
  }
  return OpenExternal(url);
}

void AddNavigationThrottle(content::NavigationThrottleRegistry& registry) {
  registry.AddThrottle(std::make_unique<AppNavigationThrottle>(registry));
}

}  // namespace web0
