#include "web0/client/browser_client.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/strings/string_util.h"
#include "build/buildflag.h"
#include "components/embedder_support/user_agent_utils.h"
#include "third_party/blink/public/common/user_agent/user_agent_metadata.h"
#include "web0/client/browser_main_parts.h"
#include "web0/client/config.h"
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

}  // namespace web0
