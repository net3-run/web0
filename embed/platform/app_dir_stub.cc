#include "web0/platform/app_dir.h"

namespace web0 {

// No domain yet: the card of the platform answers the kinds of the OS
// application with a file of its own (2006).
bool OsDirOf(AppDirKind /*kind*/,
             const std::string& /*name*/,
             std::string* /*dir*/) {
  return false;
}

}  // namespace web0
