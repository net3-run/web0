#include "web0/client/browser_client.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/logging.h"
#include "base/strings/string_util.h"
#include "build/buildflag.h"
#include "components/embedder_support/user_agent_utils.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"
#include "web0/client/browser_main_parts.h"
#include "web0/client/config.h"
#include "web0/client/site.h"
#include "web0/client/site_loader.h"
#include "web0/web0_buildflags.h"

namespace web0 {

namespace {

// The version of the client in its user agent, until the manifest of an app
// gives it.
constexpr char kBrandVersion[] = "0.1.0";
constexpr char kBrandMajorVersion[] = "0";
// The name of the client where its config has none that a user agent takes.
constexpr char kDefaultBrand[] = "web0";
// The product token of the engine in the string of its user agent.
constexpr std::string_view kEngineToken = "Chrome/";

// The name of the client as the brand of its user agent: the name of the
// config as a product token, with every other character left out.
std::string Brand() {
  std::string brand;
  for (const char c : GetConfig().name) {
    if (base::IsAsciiAlphaNumeric(c) || c == '.' || c == '_' || c == '-') {
      brand.push_back(c);
    }
  }
  return brand.empty() ? kDefaultBrand : brand;
}

// Whether the site of the config is open, which every loader of its scheme
// needs.
bool HasSite() {
  return GetConfig().site != nullptr;
}

}  // namespace

BrowserClient::BrowserClient() = default;

BrowserClient::~BrowserClient() = default;

std::unique_ptr<content::BrowserMainParts>
BrowserClient::CreateBrowserMainParts(bool /* is_integration_test */) {
  return std::make_unique<BrowserMainParts>();
}

std::string BrowserClient::GetUserAgent() {
  // With `--user-agent` on the command line this is that string, as it is
  // for Chrome: not a character of it is touched.
  std::string user_agent = embedder_support::GetUserAgent();
  if (embedder_support::GetUserAgentFromCommandLine().has_value()) {
    return user_agent;
  }
  const size_t at = user_agent.rfind(kEngineToken);
  if (at != std::string::npos) {
    user_agent.insert(at, Brand() + "/" + kBrandVersion + " ");
  }
  return user_agent;
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  blink::UserAgentMetadata metadata = embedder_support::GetUserAgentMetadata();
  if (embedder_support::GetUserAgentFromCommandLine().has_value()) {
    return metadata;
  }
  // One brand more in both lists: the engine puts it in its order itself.
  const blink::UserAgentBrandVersion brand(Brand(), kBrandMajorVersion);
  metadata.brand_version_list =
      embedder_support::GetUserAgentBrandMajorVersionList(brand);
  metadata.brand_full_version_list =
      embedder_support::GetUserAgentBrandFullVersionList(
          blink::UserAgentBrandVersion(Brand(), kBrandVersion));
  return metadata;
}

bool BrowserClient::IsDragAllowedByPolicy(
    const content::ClipboardEndpoint& /* source */,
    const struct content::DropData& /* drop_data */) {
  // The engine asks here before a drag that a page starts leaves it. The
  // feature off keeps it in the page.
  return BUILDFLAG(WEB0_DRAG_DROP);
}

mojo::PendingRemote<network::mojom::URLLoaderFactory>
BrowserClient::CreateNonNetworkNavigationURLLoaderFactory(
    const std::string& scheme,
    content::FrameTreeNodeId /* frame_tree_node_id */) {
  if (scheme != kAppScheme) {
    return {};
  }
  if (!HasSite()) {
    // The scheme is registered whether a site is behind it or not (0205): a
    // page that asks for it finds nothing, and the log says why.
    LOG(WARNING) << "web0: " << scheme << ":// is asked for, and the config "
                 << "names no site";
    return {};
  }
  return CreateSiteLoaderFactory();
}

void BrowserClient::RegisterNonNetworkWorkerMainResourceURLLoaderFactories(
    content::BrowserContext* /* browser_context */,
    const std::optional<url::Origin>& request_initiator,
    network::mojom::RequestDestination /* request_destination */,
    NonNetworkURLLoaderFactoryMap* factories) {
  // A worker of the site, and no other: the site is one origin.
  if (!HasSite() || !request_initiator || !Site::IsOrigin(*request_initiator)) {
    return;
  }
  factories->emplace(kAppScheme, CreateSiteLoaderFactory());
}

void BrowserClient::RegisterNonNetworkServiceWorkerUpdateURLLoaderFactories(
    content::BrowserContext* /* browser_context */,
    NonNetworkURLLoaderFactoryMap* factories) {
  // There is no initiator to look at here. Only a page of the site can
  // register a service worker whose script is of the site: the script and the
  // page must be of one origin.
  if (!HasSite()) {
    return;
  }
  factories->emplace(kAppScheme, CreateSiteLoaderFactory());
}

void BrowserClient::RegisterNonNetworkSubresourceURLLoaderFactories(
    int /* render_process_id */,
    int /* render_frame_id */,
    const std::optional<url::Origin>& request_initiator_origin,
    NonNetworkURLLoaderFactoryMap* factories) {
  // Only a page of the site, or a worker of it, is given a loader of the
  // scheme. A page of another origin that asks for `app://localhost/` gets
  // nothing to read the answer with, whatever it does with it.
  if (!HasSite() || !request_initiator_origin ||
      !Site::IsOrigin(*request_initiator_origin)) {
    return;
  }
  factories->emplace(kAppScheme, CreateSiteLoaderFactory());
}

}  // namespace web0
