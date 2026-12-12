#ifndef WEB0_CLIENT_APP_URL_H_
#define WEB0_CLIENT_APP_URL_H_

#include <string>
#include <string_view>

#include "base/files/file_path.h"
#include "url/gurl.h"
#include "web0/client/site.h"
#include "web0/client/window_kind.h"

// The URLs of the site of the app (1303): one place that knows how a path of
// the app becomes a page, and which URL a window of each kind loads.
namespace web0 {

// The URL of a path of the site of the app: `app://localhost/<path>`, with
// its query and its fragment, and the root for no path. A URL with a scheme
// of its own stands as it is. The windows, the startup script and the config
// all name their pages by it (1303).
inline GURL AppPageUrl(const std::string& text) {
  const GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  // A relative path may carry a query and a fragment: the site serves files
  // by path, and the page reads the other two from the URL it was given.
  std::string path = text;
  std::string query;
  std::string ref;
  const size_t mark = path.find_first_of("?#");
  if (mark != std::string::npos) {
    if (path[mark] == '#') {
      ref = path.substr(mark + 1);
    } else {
      const size_t hash = path.find('#', mark);
      if (hash == std::string::npos) {
        query = path.substr(mark + 1);
      } else {
        query = path.substr(mark + 1, hash - mark - 1);
        ref = path.substr(hash + 1);
      }
    }
    path.resize(mark);
  }
  if (path.empty()) {
    path = "/";
  } else if (path.front() != '/') {
    path.insert(0, "/");
  }
  GURL::Replacements replacements;
  replacements.SetPathStr(std::string_view(path));
  if (!query.empty()) {
    replacements.SetQueryStr(std::string_view(query));
  }
  if (!ref.empty()) {
    replacements.SetRefStr(std::string_view(ref));
  }
  return GURL(kAppUrl).ReplaceComponents(replacements);
}

// The URL of a file of the site: `app://localhost/<name>`.
inline GURL SiteUrl(const base::FilePath& path) {
  return AppPageUrl(path.BaseName().AsUTF8Unsafe());
}

// The URL a new window of `trust` loads. An application window takes a path
// of the site of the app; a web window wants the absolute URL it names, and a
// relative path is no URL at all: the answer is invalid (1602).
inline GURL WindowUrlOf(const std::string& text, WindowTrust trust) {
  if (trust != WindowTrust::kWeb) {
    return AppPageUrl(text);
  }
  const GURL url(text);
  if (!url.is_valid() || !url.has_scheme()) {
    return GURL();
  }
  return url;
}

}  // namespace web0

#endif  // WEB0_CLIENT_APP_URL_H_
