#ifndef WEB0_PLUGIN_FAST_CALL_H_
#define WEB0_PLUGIN_FAST_CALL_H_

#include "web0/include/web0_plugin.h"

namespace web0 {

struct PluginFunction;

// The env of the context that runs on `isolate` (0307): the context a fast
// call of a plugin runs in, null where none is current or alive. The reads of
// it touch no handle and no heap of V8, which the fast call forbids.
web0_pl_env_t FastEnvOf(void* isolate);

// Reads the fast entry of `desc` into `fn`, where the tags of the descriptor
// describe one the fast call takes, and hangs the binding of it on the
// function: false where the plugin lies about its tags, and for a method,
// which takes no fast entry on this host. The binding and the information of
// the call behind it live for the process, as V8 caches the address the
// template names.
bool FastOf(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn);

}  // namespace web0

#endif  // WEB0_PLUGIN_FAST_CALL_H_
