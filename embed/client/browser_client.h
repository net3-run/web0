#ifndef WEB0_CLIENT_BROWSER_CLIENT_H_
#define WEB0_CLIENT_BROWSER_CLIENT_H_

#include <memory>
#include <optional>
#include <string>

#include "content/public/browser/browser_main_parts.h"
#include "content/public/browser/content_browser_client.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"
#include "url/origin.h"

namespace content {
class ClipboardEndpoint;
struct DropData;
}  // namespace content

namespace network {
namespace mojom {
class URLLoaderFactory;
}  // namespace mojom
}  // namespace network

namespace web0 {

// What the browser process of //content asks its embedder: the parts of the
// browser process, and the name of the client as pages read it. The rest
// grows with the cards.
class BrowserClient : public content::ContentBrowserClient {
 public:
  BrowserClient();
  BrowserClient(const BrowserClient&) = delete;
  BrowserClient& operator=(const BrowserClient&) = delete;
  ~BrowserClient() override;

  // content::ContentBrowserClient:
  std::unique_ptr<content::BrowserMainParts> CreateBrowserMainParts(
      bool is_integration_test) override;
  // The string of the engine, with the client in front of its product
  // token: `web0/0.1.0 Chrome/161.0.0.0`. A page that looks for the engine
  // finds it.
  std::string GetUserAgent() override;
  // The client as a brand beside the ones of the engine.
  blink::UserAgentMetadata GetUserAgentMetadata() override;
  // A drag out of a page: let while the feature `drag-drop` is on.
  bool IsDragAllowedByPolicy(
      const content::ClipboardEndpoint& source,
      const struct content::DropData& drop_data) override;
  // The loaders of `app://localhost/` (0205). A navigation is answered by the
  // site wherever it comes from; a subresource and the main script of a
  // worker only for a page or a worker of the site, so that a page of another
  // origin is given no loader of the scheme at all; the update of a service
  // worker is answered for the same reason: only a page of the site can
  // register one.
  mojo::PendingRemote<network::mojom::URLLoaderFactory>
  CreateNonNetworkNavigationURLLoaderFactory(
      const std::string& scheme,
      content::FrameTreeNodeId frame_tree_node_id) override;
  void RegisterNonNetworkWorkerMainResourceURLLoaderFactories(
      content::BrowserContext* browser_context,
      const std::optional<url::Origin>& request_initiator,
      network::mojom::RequestDestination request_destination,
      NonNetworkURLLoaderFactoryMap* factories) override;
  void RegisterNonNetworkServiceWorkerUpdateURLLoaderFactories(
      content::BrowserContext* browser_context,
      NonNetworkURLLoaderFactoryMap* factories) override;
  void RegisterNonNetworkSubresourceURLLoaderFactories(
      int render_process_id,
      int render_frame_id,
      const std::optional<url::Origin>& request_initiator_origin,
      NonNetworkURLLoaderFactoryMap* factories) override;
  // The top level navigation of an application window that leaves the
  // trusted origins (1602): to the browser of the system, nowhere, or
  // through, as the window says.
  void CreateThrottlesForNavigation(
      content::NavigationThrottleRegistry& registry) override;
  // A scheme the engine does not load, `mailto:` among them. There is no
  // panel that asks: the client decides, and a page cannot make the system
  // ask (1602).
  bool HandleExternalProtocol(
      const GURL& url,
      base::RepeatingCallback<content::WebContents*()> web_contents_getter,
      content::FrameTreeNodeId frame_tree_node_id,
      content::NavigationUIData* navigation_data,
      bool is_primary_main_frame,
      bool is_in_fenced_frame_tree,
      network::mojom::WebSandboxFlags sandbox_flags,
      ui::PageTransition page_transition,
      bool has_user_gesture,
      const std::optional<url::Origin>& initiating_origin,
      content::RenderFrameHost* initiator_document,
      const net::IsolationInfo& isolation_info,
      mojo::PendingRemote<network::mojom::URLLoaderFactory>* out_factory)
      override;
  // A URL that //content opens without a WebContents of its own. Nothing of
  // //content makes a window here (1602): http(s) goes to the browser of the
  // system, the rest is refused.
  void OpenURL(content::SiteInstance* site_instance,
               const content::OpenURLParams& params,
               base::OnceCallback<void(content::WebContents*)> callback)
      override;
};

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_CLIENT_H_
