#include "web0/client/plugin_platform.h"

#include <string>
#include <string_view>
#include <vector>

#include "url/gurl.h"
#include "url/origin.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"
#include "web0/plugin/cap.h"

namespace web0 {

namespace {

url::Origin OriginOf(std::string_view origin) {
  return url::Origin::Create(GURL(origin));
}

// The platform of the client: the answers of the process the plugin layer
// reads.
class ClientPlatform final : public PluginPlatform {
 public:
  bool IsTrustedOrigin(std::string_view origin) const override {
    return web0::IsTrustedOrigin(OriginOf(origin));
  }
  bool IsModuleAllowed(std::string_view origin,
                       std::string_view module) const override {
    return web0::IsModuleAllowed(OriginOf(origin), module);
  }
  uint32_t AllCap() const override { return web0::AllCap(); }
  uint32_t AppPageCap() const override { return web0::AppPageCap(); }
  std::vector<std::string> ArgLi() const override {
    return GetConfig().arg_li;
  }
  std::string Name() const override { return ClientName(); }
  std::string AppDir() const override { return web0::AppDir(); }
  std::string ExeDir() const override { return web0::ExeDir(); }
  std::string Version() const override { return ClientVersion(); }
};

}  // namespace

void InstallPluginPlatform() {
  static const ClientPlatform platform;
  SetPlatformForTest(&platform);
}

}  // namespace web0
