// The module name a `web0:` URL names (1603). Both loaders parse a module
// name with this one rule: the loader of a page, and the loader of the startup
// script. They differ in what they do with the name, never in how they read
// it.

#ifndef WEB0_PLUGIN_WEB0_URL_H_
#define WEB0_PLUGIN_WEB0_URL_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "base/strings/string_util.h"

namespace web0 {

// `web0:app`, `web0:app/`, `web0://app` and `web0://app/` all name `app`. A
// path past the name names no module, nor does an empty or overlong name, or
// one that is not UTF-8: the answer is the empty string.
inline std::string ModuleOfUrl(std::string_view url) {
  constexpr std::string_view kScheme = "web0:";
  constexpr size_t kMaxNameLen = 64;
  if (!url.starts_with(kScheme)) {
    return std::string();
  }
  std::string_view rest = url.substr(kScheme.size());
  if (rest.starts_with("//")) {
    rest.remove_prefix(2);
  }
  while (!rest.empty() && rest.front() == '/') {
    rest.remove_prefix(1);
  }
  const size_t slash = rest.find('/');
  const std::string_view name = rest.substr(0, slash);
  // A slash past the name is a path, and no module has one; a single trailing
  // slash names the module all the same.
  if (slash != std::string_view::npos && !rest.substr(slash + 1).empty()) {
    return std::string();
  }
  if (name.empty() || name.size() > kMaxNameLen || !base::IsStringUTF8(name)) {
    return std::string();
  }
  return std::string(name);
}

}  // namespace web0

#endif  // WEB0_PLUGIN_WEB0_URL_H_
