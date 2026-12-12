#ifndef WEB0_CLIENT_SITE_LOADER_H_
#define WEB0_CLIENT_SITE_LOADER_H_

#include "mojo/public/cpp/bindings/pending_remote.h"

namespace network {
namespace mojom {
class URLLoaderFactory;
}  // namespace mojom
}  // namespace network

namespace web0 {

// A loader factory of `app://localhost/`, for a place //content asks one for:
// the navigation of a frame, a subresource, the main script of a worker, the
// check of a service worker's update. The factory goes when its receivers do.
mojo::PendingRemote<network::mojom::URLLoaderFactory> CreateSiteLoaderFactory();

}  // namespace web0

#endif  // WEB0_CLIENT_SITE_LOADER_H_
