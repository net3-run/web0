#ifndef WEB0_PLUGIN_WINDOW_OP_H_
#define WEB0_PLUGIN_WINDOW_OP_H_

#include <cstdint>
#include <string>

#include "web0/include/web0_plugin.h"

// One window operation of a caller, as the JS side and the ABI ask it and the
// UI thread runs it (1302, 1303). The types here depend on the ABI header and
// the standard library alone, so the UI side and the client headers can name
// an operation without the service behind it.
namespace web0 {

// What a caller is, as `web0_pl_caller_kind_t` names it.
enum class CallerKind : int32_t {
  kHost = WEB0_PL_CALLER_HOST,
  kPage = WEB0_PL_CALLER_PAGE,
  kWorker = WEB0_PL_CALLER_WORKER,
};

// Who calls: the identity the host fills from the context of the call, never
// from the arguments of the plugin.
struct HostCaller {
  CallerKind kind = CallerKind::kHost;
  // A hint of the window the caller has in hand, checked again on the UI
  // thread; 0 where there is none.
  int64_t window_id = 0;
  // The id of the context of the process.
  uint64_t context = 0;
  // The words of the frame token, or of the worker token where there is one.
  uint64_t token_hi = 0;
  uint64_t token_lo = 0;
  std::string origin;
};

// A rectangle in screen points.
struct HostRect {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 0;
  int32_t height = 0;
};

// What a `kSet` names of a rectangle (1303): one bit per side, so the sides
// the call did not write keep what the window has.
inline constexpr uint32_t kEdgeX = 1u << 0;
inline constexpr uint32_t kEdgeY = 1u << 1;
inline constexpr uint32_t kEdgeWidth = 1u << 2;
inline constexpr uint32_t kEdgeHeight = 1u << 3;
inline constexpr uint32_t kEdgeAll = kEdgeX | kEdgeY | kEdgeWidth | kEdgeHeight;

// What one window operation asks the UI thread for.
enum class WindowOpKind {
  kCreate,
  kClose,
  kShow,
  kHide,
  kBoundsGet,
  kBoundsSet,
  kMove,
  kDrag,
  kIgnoreMouse,
  kShapeSet,
  // The operations of 1303.
  kTitleGet,
  kTitleSet,
  kFocus,
  kMinimize,
  kMaximize,
  kRestore,
  // One round trip that changes what it names.
  kSet,
};

// The one ask of every window operation, from a plugin call, a page, the
// startup script or the answer of a `new_window` ask. The UI thread fills no
// second DTO: the create checks and the native options come from these
// fields.
struct WindowOp {
  WindowOpKind kind = WindowOpKind::kClose;
  // The identity of the caller, as the service filled it.
  HostCaller caller;
  int64_t window_id = 0;
  // kBoundsSet, the position of kMove, and the bounds of kSet.
  HostRect bounds;
  // kShapeSet, and the shape of kSet: the bits, and the ones the caller
  // wrote.
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  // kIgnoreMouse: the mouse goes below, and its moves still come.
  bool ignore_mouse = false;
  bool forward_mouse = false;
  // kSet: the edges of `bounds` the ask names, and the title it names. An
  // empty mask leaves the bounds alone; `title_have` says the title was
  // written, empty string included (1303).
  uint32_t bounds_have = 0;
  bool title_have = false;
  std::string title;
  // kCreate (1303): what the options of the ask named. The shape bits carry
  // the switches; the preset rides in `mode`, expanded by the UI thread.
  std::string url;
  // Whether the options wrote a url. `open` wants one; the answer of a
  // `new_window` ask may leave it out and take the one of the request.
  bool url_have = false;
  int32_t trust = WEB0_PL_TRUST_APP;
  int32_t nav = WEB0_PL_NAV_EXTERNAL;
  uint32_t cap = 0;
  // What the caller holds: the window never gets more, and a caller without
  // `win:create` makes none.
  uint32_t caller_cap = 0;
  // The startup script is the host: it holds every capability and is no
  // page.
  bool caller_is_host = false;
  int32_t mode = WEB0_PL_MODE_NORMAL;
  HostRect limit;  // min_width/height in xy, max_width/height in width/height
  HostRect origin; // x and y of the content, where the ask wrote them
  bool center = true;
  bool origin_have = false;
  std::string window_title;
  uint32_t background = 0;
  bool background_have = false;
  bool skip_taskbar = false;
  bool show = true;
  int64_t parent = 0;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_WINDOW_OP_H_
