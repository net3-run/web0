#ifndef WEB0_PLUGIN_FAST_CALL_H_
#define WEB0_PLUGIN_FAST_CALL_H_

#include "web0/include/web0_plugin.h"

namespace web0 {

struct PluginFunction;

// The env of the context that runs on `isolate` (0307): the context a fast
// call of a plugin runs in, which is the context of the call site, as the slow
// entry reads it. A function object the page hands to another context of the
// isolate runs as the context that calls it, and the fast entry and the slow
// one agree on that. Where none is current, or the context of the call is
// closed, the host throws "the plugin context is gone" on the isolate and
// answers null: the fast entry has no env to throw from, and the exception it
// reads after the call is the one of the page. The reads of the context touch
// no handle and no heap of V8, which the fast call forbids.
web0_pl_env_t FastEnvOf(void* isolate);

// Reads the fast entry of `desc` into `fn`, where the tags of the descriptor
// describe one the fast call takes, and hangs the binding of it on the
// function. A method names its receiver in tag 0, and the host binds the thunk
// that unwraps it and releases the borrows of the call; a function binds the
// entry of the plugin itself. A signature the host keeps slow registers with
// its slow entry alone. `ReadFunction` checked the shape of `desc` before it
// came here. The binding and the information of the call behind it live for
// the process, as V8 caches the address the template names.
void FastOf(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn);

}  // namespace web0

#endif  // WEB0_PLUGIN_FAST_CALL_H_
