#include "web0/client/browser_client.h"

#include <optional>
#include <string>
#include <string_view>

#include "components/embedder_support/user_agent_utils.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"
#include "web0/client/browser_main_parts.h"

namespace web0 {

namespace {

// The client as pages read it. The version is the one of the engine build,
// until the manifest of an app gives it.
constexpr char kBrand[] = "web0";
constexpr char kBrandVersion[] = "0.1.0";
constexpr char kBrandMajorVersion[] = "0";
// The product token of the engine in the string of its user agent.
constexpr std::string_view kEngineToken = "Chrome/";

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
    user_agent.insert(at, std::string(kBrand) + "/" + kBrandVersion + " ");
  }
  return user_agent;
}

blink::UserAgentMetadata BrowserClient::GetUserAgentMetadata() {
  blink::UserAgentMetadata metadata = embedder_support::GetUserAgentMetadata();
  if (embedder_support::GetUserAgentFromCommandLine().has_value()) {
    return metadata;
  }
  // One brand more in both lists: the engine puts it in its order itself.
  metadata.brand_version_list =
      embedder_support::GetUserAgentBrandMajorVersionList(
          blink::UserAgentBrandVersion(kBrand, kBrandMajorVersion));
  metadata.brand_full_version_list =
      embedder_support::GetUserAgentBrandFullVersionList(
          blink::UserAgentBrandVersion(kBrand, kBrandVersion));
  return metadata;
}

}  // namespace web0
