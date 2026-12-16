#ifndef WEB0_CLIENT_CONFIG_H_
#define WEB0_CLIENT_CONFIG_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "url/gurl.h"
#include "web0/client/policy.h"
#include "web0/client/site.h"
#include "web0/platform/native_window.h"
#include "web0/web0_buildflags.h"

namespace base {
class CommandLine;
}  // namespace base

namespace web0 {

// The switches of the client. The rest of the command line goes to //content.
inline constexpr char kSwitchTest[] = "test";

// What the client runs, and how. There is no file of the config: the entry is
// a startup script, and its directory is the site of `app://localhost/`. What
// the script sets at run time — the name, the plugin modules, the permissions, the
// windows — is 1602, 1603 and 1606.
struct Config {
  // What went wrong with the entry. The client opens nothing and says it.
  std::string error;
  // The startup script: an `app://localhost/` URL. The host runtime runs it;
  // every window is one it opens (1601, 1603).
  GURL start_script;
  // The arguments after the entry, for the startup script (1606).
  std::vector<std::string> arg_li;
  // The site of `app://localhost/` (0205): the directory of the startup
  // script. Its `entry_dir` is the root of the site, and where a relative
  // plugin path starts.
  std::unique_ptr<Site> site;
  base::FilePath entry_dir;
  // The defaults `open` of `web0:window` begins from: the built-in values. The
  // startup script gives each window its own size and shape.
  NativeWindowOptions window;
  // The policy of the process is not here: the rules the startup script
  // declares with `allow` of `web0:app` (1602) live behind the functions
  // below, so that every thread reads the same snapshot.
  // The test mode: what a page logs goes to the standard output, and a
  // window out of sight is not throttled. The scripts of the tests read the
  // pages that way.
  bool test = false;
};

// The command line as the process got it, switches and arguments in their
// order. main() gives it before anything else runs: `base::CommandLine`
// keeps the switches apart from the arguments, and the config reads what
// stood right after a switch.
void SetArgv(int argc, const char* const* argv);

// The config of the command line. The first argument is the entry, a startup
// script whose directory is the site. With no argument the entry is `main.js`
// in the working directory, else beside the executable. The arguments after
// the entry go to it. `error` says what went wrong; the rest is not to be read
// then.
Config LoadConfig(const base::CommandLine& command_line);

// The config of the process: the one of the startup, set once before
// anything of the client runs.
void SetConfig(Config config);
const Config& GetConfig();

// The rules the startup script added, compiled once and read from every
// thread. A snapshot is what a permission or an import checks.
std::shared_ptr<const Policy> PolicySnapshot();
// Adds a rule of `web0:app`'s `allow` and compiles the whole table again.
// False where the origin or a name is wrong, or where the first window is
// already there; `error` says why.
bool AddPolicyRule(const std::string& origin,
                   const std::vector<std::string>& allow_li,
                   std::string* error);

// The name of the client, as the User-Agent, the menus and a window title
// without a page title read it: `name` of `web0:app` sets it from the host thread,
// so it lives behind a lock.
std::string ClientName();
void SetClientName(std::string name);

// The directory of the startup script, as UTF-8: the root of the site and
// what `app_dir` of `web0:app` answers (1603). Empty where the config loaded
// no site.
std::string AppDir();
// The directory of the executable, as UTF-8: what `exe_dir` of `web0:app`
// answers. Empty where the path service cannot name it.
std::string ExeDir();
// The version of the client, as the user agent writes it: `version` of
// `web0:app`.
std::string ClientVersion();

// Whether a window has been made. `name` of `web0:app` is for before it: after
// the first window the name is what the pages and the menus already show.
bool HasWindow();
void MarkWindowCreated();

#if BUILDFLAG(WEB0_DEV)
// Rewinds the policy to the state before the first window, in the rebuild of
// the startup script (2005): the rules the run before declared are its own,
// and the run that follows starts from the rule the config itself carries,
// with `name`, `loadPlugin` and `allow` open again as at the first start.
// From the host thread, between the Stop of the run before and the Start of
// the one that follows — the one place where no run can call them.
void ResetPolicyForReload();
#endif

}  // namespace web0

#endif  // WEB0_CLIENT_CONFIG_H_
