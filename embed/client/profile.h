#ifndef WEB0_CLIENT_PROFILE_H_
#define WEB0_CLIENT_PROFILE_H_

#include <memory>

#include "base/files/file_path.h"
#include "content/public/browser/browser_context.h"

class SimpleFactoryKey;

namespace web0 {

class Permission;

// What every window of the client shares: the storage, the network context
// and the services behind a `BrowserContext`. One for the process, so that the
// windows share the one renderer of the single process. In memory for now: no
// card has given the client a directory of its own.
class Profile : public content::BrowserContext {
 public:
  Profile();
  Profile(const Profile&) = delete;
  Profile& operator=(const Profile&) = delete;
  ~Profile() override;

  // content::BrowserContext:
  base::FilePath GetPath() const override;
  bool IsOffTheRecord() override;
  // In memory: the zoom of a page is not kept from one run to the next.
  std::unique_ptr<content::ZoomLevelDelegate> CreateZoomLevelDelegate(
      const base::FilePath& partition_path) override;
  content::DownloadManagerDelegate* GetDownloadManagerDelegate() override;
  content::BrowserPluginGuestManager* GetGuestManager() override;
  storage::SpecialStoragePolicy* GetSpecialStoragePolicy() override;
  content::PlatformNotificationService* GetPlatformNotificationService()
      override;
  content::PushMessagingService* GetPushMessagingService() override;
  content::StorageNotificationService* GetStorageNotificationService() override;
  content::SSLHostStateDelegate* GetSSLHostStateDelegate() override;
  content::PermissionControllerDelegate* GetPermissionControllerDelegate()
      override;
  content::ClientHintsControllerDelegate* GetClientHintsControllerDelegate()
      override;
  content::BackgroundFetchDelegate* GetBackgroundFetchDelegate() override;
  content::BackgroundSyncController* GetBackgroundSyncController() override;
  content::BrowsingDataRemoverDelegate* GetBrowsingDataRemoverDelegate()
      override;

 private:
  // In memory, so off the record: the services keyed by it are told so.
  std::unique_ptr<SimpleFactoryKey> key_;
  // What the pages get when they ask for a permission. It is there before the
  // services of the context: one of them can ask on the way in.
  std::unique_ptr<Permission> permission_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_PROFILE_H_
