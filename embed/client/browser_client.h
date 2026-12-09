#ifndef WEB0_CLIENT_BROWSER_CLIENT_H_
#define WEB0_CLIENT_BROWSER_CLIENT_H_

#include <memory>
#include <string>

#include "content/public/browser/browser_main_parts.h"
#include "content/public/browser/content_browser_client.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"

namespace content {
class ClipboardEndpoint;
struct DropData;
}  // namespace content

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
};

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_CLIENT_H_
