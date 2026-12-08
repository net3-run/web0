#ifndef WEB0_PLATFORM_NATIVE_WINDOW_H_
#define WEB0_PLATFORM_NATIVE_WINDOW_H_

#include "base/functional/callback.h"
#include "ui/gfx/native_ui_types.h"

namespace web0 {

// The window of the platform around the native view of a WebContents. It
// tells its owner once it has closed; what goes then is the owner's.
class NativeWindow {
 public:
  // A window on the screen with `view` in it. `on_close` runs once, on the
  // UI thread, after the window has closed.
  static std::unique_ptr<NativeWindow> Create(gfx::NativeView view,
                                             base::OnceClosure on_close);

  virtual ~NativeWindow() = default;

  // Closes the window; `on_close` follows.
  virtual void Close() = 0;

 protected:
  NativeWindow() = default;
};

}  // namespace web0

#endif  // WEB0_PLATFORM_NATIVE_WINDOW_H_
