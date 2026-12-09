#include "web0/client/renderer_client.h"

#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_security_policy.h"
#include "web0/client/site.h"

namespace web0 {

void RendererClient::RenderThreadStarted() {
  // Blink keeps lists of its own of what a scheme may do, and //content locks
  // them right after this call. A page of the site fetches, registers service
  // workers, and sends itself as a referrer, as a page of a site does.
  const blink::WebString scheme = blink::WebString::FromLatin1(kAppScheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsSupportingFetchAPI(scheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsAllowingServiceWorkers(scheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsAllowedForReferrer(scheme);
}

}  // namespace web0
