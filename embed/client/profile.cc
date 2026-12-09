#include "web0/client/profile.h"

#include "components/keyed_service/content/browser_context_dependency_manager.h"
#include "components/keyed_service/core/dependency_manager.h"
#include "components/keyed_service/core/simple_dependency_manager.h"
#include "components/keyed_service/core/simple_factory_key.h"
#include "components/keyed_service/core/simple_key_map.h"
#include "web0/client/permission.h"

namespace web0 {

Profile::Profile() {
  key_ = std::make_unique<SimpleFactoryKey>(base::FilePath(), true);
  SimpleKeyMap::GetInstance()->Associate(this, key_.get());
  permission_ = std::make_unique<Permission>();
  // What //content registers against a browser context. The delegates it
  // asks for along the way return empty until their cards: nothing of the
  // client asks for a download or a background sync yet.
  BrowserContextDependencyManager::GetInstance()->CreateBrowserContextServices(
      this);
}

Profile::~Profile() {
  NotifyWillBeDestroyed();

  // The services of the context and the ones of its key shut down together,
  // the way content_shell does it: a service of the context can depend on
  // one of the key, never the other way round.
  DependencyManager::PerformInterlockedTwoPhaseShutdown(
      BrowserContextDependencyManager::GetInstance(), this,
      SimpleDependencyManager::GetInstance(), key_.get());

  SimpleKeyMap::GetInstance()->Dissociate(this);
  ShutdownStoragePartitions();
}

base::FilePath Profile::GetPath() const {
  // Empty is memory.
  return base::FilePath();
}

bool Profile::IsOffTheRecord() {
  return true;
}

std::unique_ptr<content::ZoomLevelDelegate> Profile::CreateZoomLevelDelegate(
    const base::FilePath& /* partition_path */) {
  return nullptr;
}

content::DownloadManagerDelegate* Profile::GetDownloadManagerDelegate() {
  return nullptr;
}

content::BrowserPluginGuestManager* Profile::GetGuestManager() {
  return nullptr;
}

storage::SpecialStoragePolicy* Profile::GetSpecialStoragePolicy() {
  return nullptr;
}

content::PlatformNotificationService*
Profile::GetPlatformNotificationService() {
  return nullptr;
}

content::PushMessagingService* Profile::GetPushMessagingService() {
  return nullptr;
}

content::StorageNotificationService* Profile::GetStorageNotificationService() {
  return nullptr;
}

content::SSLHostStateDelegate* Profile::GetSSLHostStateDelegate() {
  return nullptr;
}

content::PermissionControllerDelegate*
Profile::GetPermissionControllerDelegate() {
  return permission_.get();
}

content::ClientHintsControllerDelegate*
Profile::GetClientHintsControllerDelegate() {
  return nullptr;
}

content::BackgroundFetchDelegate* Profile::GetBackgroundFetchDelegate() {
  return nullptr;
}

content::BackgroundSyncController* Profile::GetBackgroundSyncController() {
  return nullptr;
}

content::BrowsingDataRemoverDelegate*
Profile::GetBrowsingDataRemoverDelegate() {
  return nullptr;
}

}  // namespace web0
