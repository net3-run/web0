#ifndef WEB0_PLUGIN_WINDOW_OPTIONS_H_
#define WEB0_PLUGIN_WINDOW_OPTIONS_H_

#include <string>

#include "v8/include/v8-forward.h"
#include "web0/plugin/window_op.h"

// The one reader of the options object of `open` (1603, 1604): the startup
// script, a page and the answer of a `new_window` ask all come through here,
// and the object becomes a `WindowOp` before anything of the host sees it.
namespace web0 {

// Reads `options` over the defaults of `seed` into `out`. The seed carries
// who asks, what it holds and the defaults of the client. `open` wants a url;
// the answer of a `new_window` ask may leave it out and keep the one of the
// request. False and `error` where an option is not one the ABI names, or
// where a getter threw and left its exception pending.
bool ReadWindowOp(v8::Isolate* isolate,
                  v8::Local<v8::Context> context,
                  v8::Local<v8::Value> options,
                  const WindowOp* seed,
                  WindowOp* out,
                  std::string* error);

}  // namespace web0

#endif  // WEB0_PLUGIN_WINDOW_OPTIONS_H_
