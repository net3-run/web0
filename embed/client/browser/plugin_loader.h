#ifndef WEB0_CLIENT_BROWSER_PLUGIN_LOADER_H_
#define WEB0_CLIENT_BROWSER_PLUGIN_LOADER_H_

#include "mojo/public/cpp/bindings/pending_remote.h"

namespace network::mojom {
class URLLoaderFactory;
}  // namespace network::mojom

namespace web0 {

// The factory of `web0:<module>`: a module of the functions a plugin
// registered or of the client itself, written as the few lines of JavaScript
// the page imports. The browser says by the policy of the caller's origin
// whether a plugin module is there at all (0302). The grant crops the values
// of a builtin, never the source alone: `__web0Bind` crops them again on the
// thread of the page (1603).
mojo::PendingRemote<network::mojom::URLLoaderFactory>
CreatePluginLoaderFactory();

}  // namespace web0

#endif  // WEB0_CLIENT_BROWSER_PLUGIN_LOADER_H_

