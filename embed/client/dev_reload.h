#ifndef WEB0_CLIENT_DEV_RELOAD_H_
#define WEB0_CLIENT_DEV_RELOAD_H_

#include "base/functional/callback.h"

namespace web0 {

// The stdin line protocol of the dev build (2005): a background thread reads
// the standard input a line at a time, and a `reload` line comes back to the
// caller as `on_reload`, on the runner the closure was bound to. Any other
// line is ignored, and the end of the input ends the reader, not the client.
// Only the dev build has it: nowhere else does the client read.
void StartDevReloadListener(base::RepeatingClosure on_reload);

}  // namespace web0

#endif  // WEB0_CLIENT_DEV_RELOAD_H_
