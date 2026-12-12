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

// What happened to a window, as the listeners of the manager get it. The
// kinds the native window and the page make alike; the manager turns them
// into the events of the plugins (1302, 1303). The close of the window is no
// kind of this list: `WindowClosed` says it, once the window is gone.
enum class WindowEventKind {
  kMoved,
  kResized,
  kFocused,
  kBlurred,
  // The window came back, or went off the screen.
  kShown,
  kHidden,
  // The first document of the window finished loading (1303).
  kReady,
  // The text of the title bar changed (1303).
  kTitle,
  // The page of the window stopped answering (1303).
  kUnresponsive,
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_KIND_H_
