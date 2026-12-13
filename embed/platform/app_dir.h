// The directories of the OS application (2006): the one interface every
// platform answers. The answer of macOS is beside the sources of its window
// system, in `mac/`; a platform with no domain for a kind yet links the
// stub of `app_dir_stub.cc`, and the card of the platform replaces it with
// a file of its own. The client never writes the platform here: the layer
// keeps the platform work under `platform/`, as `native_window.h` does.

#ifndef WEB0_PLATFORM_APP_DIR_H_
#define WEB0_PLATFORM_APP_DIR_H_

#include <string>

#include "web0/plugin/builtin.h"

namespace web0 {

// The directory of the OS application that `kind` names, for the client
// `name`: the domain the OS keeps for an application, with the name
// appended. The path is computed here and never created. False where the
// platform has no domain for the kind yet.
bool OsDirOf(AppDirKind kind, const std::string& name, std::string* dir);

}  // namespace web0

#endif  // WEB0_PLATFORM_APP_DIR_H_
