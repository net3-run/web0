#ifndef WEB0_CLIENT_SECURITY_H_
#define WEB0_CLIENT_SECURITY_H_

#include "url/gurl.h"
#include "url/origin.h"

namespace content {
class NavigationThrottleRegistry;
}  // namespace content

namespace web0 {

// Whether the page of `origin` may enter an application window: the site
// itself always may, and so may a page a rule of the policy is about (1602).
bool IsTrustedOrigin(const url::Origin& origin);

// Whether `url` is one of the trusted origins.
bool IsTrustedUrl(const GURL& url);

// Whether a scheme is handed to the system: http(s), `mailto:` and `tel:`.
// The schemes with a handler a user expects; the rest is refused.
bool IsHandOffUrl(const GURL& url);

// Opens `url` in the browser of the system. In the test mode nothing is
// opened: the log says what would have gone there, which is what a test
// asserts on.
bool OpenInSystemBrowser(const GURL& url);

// Adds the throttle that keeps the top level navigation of an application
// window from leaving the trusted origins without a decision of the script:
// to the browser of the system, nowhere, or through (1602).
void AddNavigationThrottle(content::NavigationThrottleRegistry& registry);

}  // namespace web0

#endif  // WEB0_CLIENT_SECURITY_H_
