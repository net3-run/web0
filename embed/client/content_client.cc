#include "web0/client/content_client.h"

#include "base/memory/ref_counted_memory.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/resource/resource_bundle.h"
#include "web0/client/site.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

ContentClient::ContentClient() = default;

ContentClient::~ContentClient() = default;

// Everything comes out of the one pak of the client, which
// ContentMainDelegate::PreSandboxStartup() put into the resource bundle.

void ContentClient::AddAdditionalSchemes(Schemes* schemes) {
  // The site of an application (0205): a standard scheme with a host, so that
  // its pages have an origin; a secure one, so that a page of it is a secure
  // context; and one whose pages may register service workers. It is
  // registered whether the config names a site or not: the registry locks
  // here, and a scheme is not added to it after.
  schemes->standard_schemes.push_back(kAppScheme);
  schemes->secure_schemes.push_back(kAppScheme);
  schemes->service_worker_schemes.push_back(kAppScheme);

  // The plugin modules (0302): a standard scheme of the process, so
  // that `web0:<name>` has an origin and a fetch; secure and CORS enabled,
  // so that a module of it may be imported by a page.
  schemes->standard_schemes.push_back(kPluginScheme);
  schemes->secure_schemes.push_back(kPluginScheme);
  schemes->cors_enabled_schemes.push_back(kPluginScheme);
}

std::u16string ContentClient::GetLocalizedString(int message_id) {
  return l10n_util::GetStringUTF16(message_id);
}

std::string_view ContentClient::GetDataResource(
    int resource_id,
    ui::ResourceScaleFactor scale_factor) {
  return ui::ResourceBundle::GetSharedInstance().GetRawDataResourceForScale(
      resource_id, scale_factor);
}

scoped_refptr<base::RefCountedMemory> ContentClient::GetDataResourceBytes(
    int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceBytes(
      resource_id);
}

std::string ContentClient::GetDataResourceString(int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().LoadDataResourceString(
      resource_id);
}

gfx::Image& ContentClient::GetNativeImageNamed(int resource_id) {
  return ui::ResourceBundle::GetSharedInstance().GetNativeImageNamed(
      resource_id);
}

}  // namespace web0
