#ifndef WEB0_CLIENT_HOST_HOST_SERVICES_H_
#define WEB0_CLIENT_HOST_HOST_SERVICES_H_

#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "web0/client/host/window_open.h"

namespace web0::host {

// What loading plugin modules of `web0:app` comes to: empty `error` where the load
// ran. A plugin that is missing or refused is logged and skipped, not an
// error of the call (0302, 1606).
struct PluginLoadResult {
  std::string error;
};

using LoadPluginCallback = base::OnceCallback<void(PluginLoadResult)>;
using LoadPluginFn = base::RepeatingCallback<void(
    const std::vector<std::string>&,
    LoadPluginCallback)>;

// The app name changed: the UI thread rebuilds what shows it.
using UpdateNameFn = base::RepeatingCallback<void(const std::string&)>;

// `keepAlive(on)` of `web0:app` (1604): the script keeps the app alive at
// zero windows, or stops to.
using KeepAliveFn = base::RepeatingCallback<void(bool on)>;

// `exit(code)` of `web0:app` (1604): the app closes its windows and quits,
// with `code` as the exit code. No `before_quit` goes out.
using ExitAppFn = base::RepeatingCallback<void(int code)>;

// The answer of the startup script for a `new_window` ask (1604): `open`
// where the script answered with a set of options of `open`, which the UI
// thread then builds; a refusal where it did not. An ask that timed out
// already takes no more answers.
using NewWindowAnswerFn =
    base::RepeatingCallback<void(uint64_t request, bool open,
                                 const OpenWindowOptions& ask)>;

// The UI side of the host thread: what the startup script asks the browser
// process for. Every call comes from the host thread; each implementation
// posts to the UI thread and returns the result to the host thread.
struct HostServices {
  OpenWindowFn open_window;
  LoadPluginFn load_plugin;
  UpdateNameFn update_name;
  // The lifecycle calls of 1604.
  KeepAliveFn keep_alive;
  ExitAppFn exit_app;
  NewWindowAnswerFn new_window_answer;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_HOST_SERVICES_H_
