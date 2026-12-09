#ifndef WEB0_CLIENT_CONTENT_MAIN_DELEGATE_H_
#define WEB0_CLIENT_CONTENT_MAIN_DELEGATE_H_

#include <memory>
#include <optional>

#include "content/public/app/content_main_delegate.h"

namespace content {
class ContentClient;
class ContentRendererClient;
}  // namespace content

namespace web0 {

class BrowserClient;
class RendererClient;

// The places of the startup of //content that the client fills: which
// clients answer for it, the one process it runs in, and where its
// resources are.
class ContentMainDelegate : public content::ContentMainDelegate {
 public:
  ContentMainDelegate();
  ContentMainDelegate(const ContentMainDelegate&) = delete;
  ContentMainDelegate& operator=(const ContentMainDelegate&) = delete;
  ~ContentMainDelegate() override;

  content::ContentClient* CreateContentClient() override;
  content::ContentRendererClient* CreateContentRendererClient() override;
  std::optional<int> BasicStartupComplete() override;
  void PreSandboxStartup() override;
  std::optional<int> PreBrowserMain() override;
  content::ContentBrowserClient* CreateContentBrowserClient() override;

 private:
  // They live as long as the process: //content keeps the raw pointers.
  std::unique_ptr<content::ContentClient> content_client_;
  std::unique_ptr<BrowserClient> browser_client_;
  std::unique_ptr<RendererClient> renderer_client_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_CONTENT_MAIN_DELEGATE_H_
