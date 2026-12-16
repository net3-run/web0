#ifndef WEB0_PLUGIN_WINDOW_OPTIONS_H_
#define WEB0_PLUGIN_WINDOW_OPTIONS_H_

#include <string>

#include "v8/include/v8-forward.h"
#include "web0/plugin/window_op.h"

// The one reader of the options object of `open` (1603, 1604): the startup
// script, a page and the answer of a `new_window` ask all come through here,
// and the object becomes a `WindowOp` before anything of the host sees it.
namespace web0 {

class PluginContext;

// Makes the keys of the fixed fields of the options object on `owner`: the
// context calls it when it is made, so a read of the options finds its keys
// and makes no string.
void WindowKeyInit(PluginContext* owner);

// Reads `options` over the defaults of `seed` into `out`. `owner` is the
// context of the call, which names who asks. The seed carries what it holds
// and the defaults of the client. `open` wants a url; the answer of a
// `new_window` ask may leave it out and keep the one of the request. False and
// `error` where an option is not one the ABI names, or where a getter threw
// and left its exception pending.
bool ReadWindowOp(PluginContext* owner,
                  v8::Local<v8::Value> options,
                  const WindowOp* seed,
                  WindowOp* out,
                  std::string* error);

}  // namespace web0

#endif  // WEB0_PLUGIN_WINDOW_OPTIONS_H_
