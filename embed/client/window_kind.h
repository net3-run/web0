#ifndef WEB0_CLIENT_WINDOW_KIND_H_
#define WEB0_CLIENT_WINDOW_KIND_H_

namespace web0 {

// What a window may show. An application window loads what the app ships and
// may have a privileged shape; a web window loads any URL and is always
// ordinary (1301, 1602).
enum class WindowTrust {
  kApp,
  kWeb,
};

// Where a top level navigation of an application window may go when it
// leaves the trusted origins: to the browser of the system, nowhere, or
// through. A web window has no say here: it loads any URL by definition.
enum class NavPolicy {
  kExternal,
  kDeny,
  kAllow,
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_KIND_H_
