#include "web0/client/browser_client.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "build/buildflag.h"
#include "components/embedder_support/user_agent_utils.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "net/base/isolation_info.h"
#include "services/network/public/mojom/url_loader_factory.mojom.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"
#include "web0/client/browser/plugin_loader.h"
#include "web0/client/browser_main_parts.h"
#include "web0/client/config.h"
#include "web0/client/security.h"
#include "web0/client/site.h"
#include "web0/client/site_loader.h"
#include "web0/client/window.h"
#include "web0/client/window_mgr.h"
#include "web0/plugin/plugin_host.h"
#include "web0/web0_buildflags.h"

namespace web0 {

namespace {

// The version of the client in its user agent, until the manifest of an app
// gives it. The string itself is `ClientVersion` of the config (1603).
constexpr char kBrandMajorVersion[] = "0";
// The name of the client where its config has none that a user agent takes.
constexpr char kDefaultBrand[] = "web0";
// The product token of the engine in the string of its user agent.
constexpr std::string_view kEngineToken = "Chrome/";

// The name of the client as the brand of its user agent: the name of the
// config as a product token, with every other character left out.
std::string Brand(const std::string& name) {
  std::string brand;
  brand.reserve(name.size());
  for (const char c : name) {
    if (base::IsAsciiAlphaNumeric(c) || c == '.' || c == '_' || c == '-') {
      brand.push_back(c);
    }
  }
  return brand.empty() ? kDefaultBrand : brand;
}

// The user agent of the client, as the engine builds it with the brand in
// front of its product token. The engine's own string is asked once: a name
// the startup script sets later is another brand.
std::string UserAgentText(const std::string& name) {
  std::string user_agent = embedder_support::GetUserAgent();
  if (embedder_support::GetUserAgentFromCommandLine().has_value()) {
    return user_agent;
  }
  const size_t at = user_agent.rfind(kEngineToken);
  if (at != std::string::npos) {
    user_agent.insert(at, Brand(name) + "/" + ClientVersion() + " ");
  }
  return user_agent;
}

// The metadata of the user agent, with the brand beside the ones of the
// engine in both lists.
blink::UserAgentMetadata UserAgentMetadataOf(const std::string& name) {
  blink::UserAgentMetadata metadata = embedder_support::GetUserAgentMetadata();
  if (embedder_support::GetUserAgentFromCommandLine().has_value()) {
    return metadata;
  }
  // One brand more in both lists: the engine puts it in its order itself.
  const std::string brand_name = Brand(name);
  metadata.brand_version_list =
      embedder_support::GetUserAgentBrandMajorVersionList(
          blink::UserAgentBrandVersion(brand_name, kBrandMajorVersion));
  metadata.brand_full_version_list =
      embedder_support::GetUserAgentBrandFullVersionList(
          blink::UserAgentBrandVersion(brand_name, ClientVersion()));
  return metadata;
}

// The user agent of the process and its metadata, built once for a name and
// a version of the client: both read every request otherwise. The startup
// script sets the name before the first window, so its change starts a new
// pair.
struct UserAgentCache {
  base::Lock lock;
  std::string name;
  std::string version;
  std::string text;
  blink::UserAgentMetadata metadata;
};

// Whether `cache` holds the user agent of `name` and `version`.
bool Fresh(const UserAgentCache& cache,
           const std::string& name,
           const std::string& version) {
  return name == cache.name && version == cache.version;
}

// Updates `cache` for `name` and `version`; the caller holds its lock.
void Refresh(UserAgentCache& cache,
             const std::string& name,
             const std::string& version) {
  cache.name = name;
  cache.version = version;
  cache.text = UserAgentText(name);
  cache.metadata = UserAgentMetadataOf(name);
}

UserAgentCache& UserAgent() {
  static base::NoDestructor<UserAgentCache> cache;
  return *cache;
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
  UserAgentCache& cache = UserAgent();
  base::AutoLock lock(cache.lock);
  const std::string name = ClientName();
  const std::string version = ClientVersion();
  if (!Fresh(cache, name, version)) {
    Refresh(cache, name, version);
  }
  return cache.text;
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  UserAgentCache& cache = UserAgent();
  base::AutoLock lock(cache.lock);
  const std::string name = ClientName();
  const std::string version = ClientVersion();
  if (!Fresh(cache, name, version)) {
    Refresh(cache, name, version);
  }
  return cache.metadata;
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
    content::FrameTreeNodeId frame_tree_node_id) {
  if (scheme != kAppScheme) {
    return {};
  }
  // The throttle refused the navigation already; the loader is the second
  // gate. A navigation that resolves to no window of the client, and one of a
  // web window whose script did not write `allow`, gets no factory for the app
  // scheme. This factory is for navigations alone: the subresources of a page
  // ask for theirs through the subresource factories, which check the source.
  content::WebContents* contents =
      content::WebContents::FromFrameTreeNodeId(frame_tree_node_id);
  WindowManager* windows = BrowserMainParts::WindowTable();
  const Window* window =
      windows && contents ? windows->FindByContents(contents) : nullptr;
  if (!window) {
    LOG(WARNING) << "web0: the app site is asked for by a page that is not a "
                    "window";
    return {};
  }
  if (window->trust() == WindowTrust::kWeb &&
      window->nav() != NavPolicy::kAllow) {
    LOG(WARNING) << "web0: a web window may not load " << scheme << "://";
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
  if (HasSite() && request_initiator && Site::IsOrigin(*request_initiator)) {
    factories->emplace(kAppScheme, CreateSiteLoaderFactory());
    // The worker has no frame of its own: a builtin module it imports is
    // cropped by the one window of its origin (1603).
    factories->emplace(kPluginScheme, CreatePluginLoaderFactory());
  }
}

void BrowserClient::RegisterNonNetworkServiceWorkerUpdateURLLoaderFactories(
    content::BrowserContext* /* browser_context */,
    NonNetworkURLLoaderFactoryMap* factories) {
  // There is no initiator to look at here. Only a page of the site can
  // register a service worker whose script is of the site: the script and the
  // page must be of one origin.
  if (HasSite()) {
    factories->emplace(kAppScheme, CreateSiteLoaderFactory());
  }
}

void BrowserClient::RegisterNonNetworkSubresourceURLLoaderFactories(
    int /* render_process_id */,
    int /* render_frame_id */,
    const std::optional<url::Origin>& request_initiator_origin,
    NonNetworkURLLoaderFactoryMap* factories) {
  // Only a page of the site, or a worker of it, is given a loader of either
  // scheme. A page of another origin that asks for `app://localhost/` or
  // imports `web0:` gets nothing to read the answer with, whatever it does
  // with it: no pipe is opened for it at all. The plugin loader asks the
  // policy again with the origin of the frame or worker that asks (0302);
  // the grant of the window is the token of the frame, never a value of JS
  // (1603).
  if (HasSite() && request_initiator_origin &&
      Site::IsOrigin(*request_initiator_origin)) {
    factories->emplace(kAppScheme, CreateSiteLoaderFactory());
    factories->emplace(kPluginScheme, CreatePluginLoaderFactory());
  }
}

void BrowserClient::CreateThrottlesForNavigation(
    content::NavigationThrottleRegistry& registry) {
  // The throttle looks at the window that is loading: a web window has no
  // say, an application window leaves the app only as its script decided.
  AddNavigationThrottle(registry);
}

bool BrowserClient::HandleExternalProtocol(
    const GURL& url,
    base::RepeatingCallback<content::WebContents*()> web_contents_getter,
    content::FrameTreeNodeId /* frame_tree_node_id */,
    content::NavigationUIData* /* navigation_data */,
    bool is_primary_main_frame,
    bool /* is_in_fenced_frame_tree */,
    network::mojom::WebSandboxFlags /* sandbox_flags */,
    ui::PageTransition /* page_transition */,
    bool has_user_gesture,
    const std::optional<url::Origin>& initiating_origin,
    content::RenderFrameHost* /* initiator_document */,
    const net::IsolationInfo& /* isolation_info */,
    mojo::PendingRemote<network::mojom::URLLoaderFactory>* /* out_factory */) {
  // There is no panel that asks the user. Only the top level of an
  // application window may hand a scheme to the system, and only for the
  // schemes that have a handler a user would expect: anything else is
  // refused, and the log says so. A web window's page is not of the app and
  // gets no hand-off at all.
  content::WebContents* contents =
      web_contents_getter ? web_contents_getter.Run() : nullptr;
  WindowManager* windows = BrowserMainParts::WindowTable();
  const Window* window =
      windows ? windows->FindByContents(contents) : nullptr;
  // The hand-off is for the app's own page, not for whatever a remote
  // document put in an application window: the source says who asks, as it
  // does for every capability. A scheme that starts an application of the
  // system needs a gesture the user made.
  const bool app = window && window->trust() == WindowTrust::kApp;
  const bool app_origin =
      initiating_origin.has_value() && Site::IsOrigin(*initiating_origin);
  const bool gestured =
      url.SchemeIsHTTPOrHTTPS() || has_user_gesture;
  const bool hand_off =
      app && app_origin && is_primary_main_frame && gestured && IsHandOffUrl(url);
  if (!hand_off) {
    LOG(INFO) << "web0: " << url.possibly_invalid_spec()
              << " is not handed to the system";
    return true;
  }
  LOG(INFO) << "web0: " << url.possibly_invalid_spec()
            << " goes to the browser of the system";
  if (!OpenInSystemBrowser(url)) {
    LOG(WARNING) << "web0: the system browser did not take "
                 << url.possibly_invalid_spec();
  }
  return true;
}

void BrowserClient::OpenURL(
    content::SiteInstance* /* site_instance */,
    const content::OpenURLParams& params,
    base::OnceCallback<void(content::WebContents*)> callback) {
  // Nothing of //content makes a window of its own. Only the app's own page
  // hands a URL to the system; a remote document or a web window has no
  // hand-off. The callback says no WebContents came of it. The app site is
  // not a URL a page opens in a window: an origin that is not the app has no
  // way to make one.
  const bool site =
      params.initiator_origin && Site::IsOrigin(*params.initiator_origin);
  if (params.url.SchemeIs(kAppScheme) && !site) {
    LOG(WARNING) << "web0: " << params.url.possibly_invalid_spec()
                 << " may not be opened as a window";
  } else if (site && params.url.SchemeIsHTTPOrHTTPS()) {
    OpenInSystemBrowser(params.url);
  } else {
    LOG(INFO) << "web0: no window for " << params.url.possibly_invalid_spec();
  }
  std::move(callback).Run(nullptr);
}

}  // namespace web0
