#ifndef WEB0_CLIENT_PLUGIN_PLATFORM_H_
#define WEB0_CLIENT_PLUGIN_PLATFORM_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace web0 {

// What the plugin layer asks of the client (1704): the trusted origins, the
// modules a page may import, the capabilities of the app, and the answers of
// `web0:app`. The interface names no type of the client, so `embed/plugin`
// reads the client through this one bridge and includes no other client
// header.
class PluginPlatform {
 public:
  PluginPlatform() = default;
  PluginPlatform(const PluginPlatform&) = delete;
  PluginPlatform& operator=(const PluginPlatform&) = delete;
  virtual ~PluginPlatform() = default;

  // Whether the page of `origin` is one the client trusts (1602).
  virtual bool IsTrustedOrigin(std::string_view origin) const = 0;
  // Whether the page of `origin` may import `module`, a plugin or a module of
  // the client (1602, 1609).
  virtual bool IsModuleAllowed(std::string_view origin,
                               std::string_view module) const = 0;
  // The capabilities of the startup script, and the ones an application page
  // holds without a grant (1602).
  virtual uint32_t AllCap() const = 0;
  virtual uint32_t AppPageCap() const = 0;
  // The arguments after the entry, for the startup script (1606).
  virtual std::vector<std::string> ArgLi() const = 0;
  // The answers of `web0:app`: the name of the client, the directories of the
  // site and of the executable, and the version (1603).
  virtual std::string Name() const = 0;
  virtual std::string AppDir() const = 0;
  virtual std::string ExeDir() const = 0;
  virtual std::string Version() const = 0;
};

// The platform of the process: the client installs its own before the first
// context, and a test of the plugin layer puts its own in its place.
const PluginPlatform& Platform();
void SetPlatformForTest(const PluginPlatform* platform);

// Makes the platform of the client the one `Platform()` answers: once, on the
// UI thread, before the startup script or a page gets a context.
void InstallPluginPlatform();

}  // namespace web0

#endif  // WEB0_CLIENT_PLUGIN_PLATFORM_H_
