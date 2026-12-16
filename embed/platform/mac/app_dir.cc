#include "web0/platform/app_dir.h"

#include <string>

#include "base/files/file_path.h"
#include "base/path_service.h"

namespace web0 {

// The keys of `//base` name the domains of macOS: the data of an
// application, its cache, and the temporary directory of the system. The
// settings share the domain of the data, as they do on macOS.
bool OsDirOf(AppDirKind kind, const std::string& name, std::string* dir) {
  base::FilePath domain;
  switch (kind) {
    case AppDirKind::kData:
    case AppDirKind::kConfig:
      if (!base::PathService::Get(base::DIR_APP_DATA, &domain)) {
        return false;
      }
      break;
    case AppDirKind::kCache:
      if (!base::PathService::Get(base::DIR_CACHE, &domain)) {
        return false;
      }
      break;
    case AppDirKind::kTemp:
      if (!base::PathService::Get(base::DIR_TEMP, &domain)) {
        return false;
      }
      break;
  }
  *dir = domain.Append(name).AsUTF8Unsafe();
  return true;
}

}  // namespace web0
