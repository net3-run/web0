#include "web0/client/permission.h"

#include <optional>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/logging.h"
#include "content/public/browser/permission_request_description.h"
#include "content/public/browser/permission_result.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "web0/client/policy.h"

namespace web0 {

namespace {

// What says that a descriptor names no permission the engine knows.
constexpr std::string_view kUnknown = "?";

// The answer to a page: the one for a yes, or the one for a no.
content::PermissionResult ResultOf(bool allowed) {
  return content::PermissionResult(
      allowed ? blink::mojom::PermissionStatus::GRANTED
              : blink::mojom::PermissionStatus::DENIED);
}

// The permission a descriptor names, where it names one the engine has.
std::optional<blink::PermissionType> TypeOf(
    const blink::mojom::PermissionDescriptorPtr& descriptor) {
  return descriptor
             ? blink::MaybePermissionDescriptorToPermissionType(descriptor)
             : std::nullopt;
}

// Whether the policy lets the page of `origin` have what a descriptor names.
// A descriptor that names nothing the engine has is allowed by nobody.
bool Allowed(std::optional<blink::PermissionType> type,
             const url::Origin& origin,
             bool fenced) {
  return type && IsAllowed(origin, *type, fenced);
}

// The name of what a descriptor asks for, as the log has it: `?` where it
// names nothing the engine has.
std::string_view AskedNameOf(std::optional<blink::PermissionType> type) {
  const std::string_view name = type ? NameOf(*type) : std::string_view();
  return name.empty() ? kUnknown : name;
}

}  // namespace

Permission::Permission() = default;

Permission::~Permission() = default;

void Permission::RequestPermissionsFromCurrentDocument(
    content::RenderFrameHost* render_frame_host,
    const content::PermissionRequestDescription& request_description,
    base::OnceCallback<void(const std::vector<content::PermissionResult>&)>
        callback) {
  // The page asks for itself, by the origin of its own frame. A frame in a
  // fenced frame gets nothing to answer with, whoever its origin is.
  const url::Origin origin = render_frame_host->GetLastCommittedOrigin();
  const bool fenced = render_frame_host->IsNestedWithinFencedFrame();
  std::vector<content::PermissionResult> result_li;
  result_li.reserve(request_description.permissions.size());
  for (const blink::mojom::PermissionDescriptorPtr& descriptor :
       request_description.permissions) {
    const std::optional<blink::PermissionType> type = TypeOf(descriptor);
    const bool allowed = Allowed(type, origin, fenced);
    if (!allowed) {
      // A page that asks and gets no is in the log: in development, that is
      // how a missing rule shows. A query is not logged: under a policy that
      // denies by default they would not stop.
      LOG(WARNING) << "web0: the policy denies " << AskedNameOf(type) << " to "
                   << origin.Serialize();
    }
    result_li.push_back(ResultOf(allowed));
  }
  std::move(callback).Run(result_li);
}

blink::mojom::PermissionStatus Permission::GetPermissionStatus(
    const blink::mojom::PermissionDescriptorPtr& permission,
    const GURL& requesting_origin,
    const GURL& /* embedding_origin */) {
  // Who embeds whom is //content's to say, by the permissions policy of the
  // frame.
  return Allowed(TypeOf(permission), url::Origin::Create(requesting_origin),
                 false)
             ? blink::mojom::PermissionStatus::GRANTED
             : blink::mojom::PermissionStatus::DENIED;
}

content::PermissionResult
Permission::GetPermissionResultForOriginWithoutContext(
    const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
    const url::Origin& requesting_origin,
    const url::Origin& /* embedding_origin */) {
  return ResultOf(
      Allowed(TypeOf(permission_descriptor), requesting_origin, false));
}

content::PermissionResult Permission::GetPermissionResultForCurrentDocument(
    const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
    content::RenderFrameHost* render_frame_host,
    bool /* should_include_device_status */) {
  // There is no device of its own to ask about: the camera and the
  // microphone go by the same answer.
  if (!render_frame_host) {
    return ResultOf(false);
  }
  return ResultOf(Allowed(TypeOf(permission_descriptor),
                          render_frame_host->GetLastCommittedOrigin(),
                          render_frame_host->IsNestedWithinFencedFrame()));
}

content::PermissionResult Permission::GetPermissionResultForWorker(
    const blink::mojom::PermissionDescriptorPtr& permission_descriptor,
    content::RenderProcessHost* /* render_process_host */,
    const GURL& worker_origin) {
  // A worker asks for itself, by its own origin.
  return ResultOf(Allowed(TypeOf(permission_descriptor),
                          url::Origin::Create(worker_origin), false));
}

void Permission::ResetPermission(blink::PermissionType /* permission */,
                                 const GURL& /* requesting_origin */,
                                 const GURL& /* embedding_origin */) {
  // Nothing is kept, so there is nothing to put back.
}

}  // namespace web0
