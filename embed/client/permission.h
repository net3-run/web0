#ifndef WEB0_CLIENT_PERMISSION_H_
#define WEB0_CLIENT_PERMISSION_H_

#include <vector>

#include "content/public/browser/permission_controller_delegate.h"
#include "url/origin.h"

namespace content {
class RenderFrameHost;
class RenderProcessHost;
struct PermissionRequestDescription;
}  // namespace content

namespace web0 {

// What //content asks about the permissions of the pages. One for the process,
// beside the profile.
class Permission final : public content::PermissionControllerDelegate {
 public:
  Permission();
  Permission(const Permission&) = delete;
  Permission& operator=(const Permission&) = delete;
  ~Permission() override;

  // content::PermissionControllerDelegate:
  void RequestPermissionsFromCurrentDocument(
      content::RenderFrameHost* render_frame_host,
      const content::PermissionRequestDescription& request_description,
      base::OnceCallback<void(const std::vector<content::PermissionResult>&)>
          callback) override;
  blink::mojom::PermissionStatus GetPermissionStatus(
      const blink::mojom::PermissionDescriptorPtr& permission,
      const GURL& requesting_origin,
      const GURL& embedding_origin) override;
  content::PermissionResult GetPermissionResultForOriginWithoutContext(
      const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
      const url::Origin& requesting_origin,
      const url::Origin& embedding_origin) override;
  content::PermissionResult GetPermissionResultForCurrentDocument(
      const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
      content::RenderFrameHost* render_frame_host,
      bool should_include_device_status) override;
  content::PermissionResult GetPermissionResultForWorker(
      const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
      content::RenderProcessHost* render_process_host,
      const GURL& worker_origin) override;
  void ResetPermission(blink::PermissionType permission,
                       const GURL& requesting_origin,
                       const GURL& embedding_origin) override;
};

}  // namespace web0

#endif  // WEB0_CLIENT_PERMISSION_H_
