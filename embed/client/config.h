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

namespace base {
class CommandLine;
}  // namespace base

namespace web0 {

// The switches of the client. The rest of the command line goes to //content.
inline constexpr char kSwitchConfig[] = "config";
inline constexpr char kSwitchFrameless[] = "frameless";
inline constexpr char kSwitchFullscreen[] = "fullscreen";
inline constexpr char kSwitchTest[] = "test";
inline constexpr char kSwitchWindowSize[] = "window-size";

// The file of the config beside the executable, read where no switch names
// one.
inline constexpr base::FilePath::CharType kConfigName[] =
    FILE_PATH_LITERAL("client.json");

// What the client runs, and how.
struct Config {
  // What went wrong with the file of the config: the client opens nothing
  // and says it. Empty when all is well.
  std::string error;
  // The page or the URL of every window to open.
  std::vector<GURL> start_li;
  // The name of the client: in the User-Agent, in the title of a window until
  // its page has one, and in the menus. `web0` where nothing names it.
  std::string name = "web0";
  // The site of `app://localhost/` (0205), where the config names a directory
  // of pages. Nothing where it names none: then the scheme serves nothing.
  std::unique_ptr<Site> site;
  // How the windows come up.
  NativeWindowOptions window;
  // A page asking for a new window gets one.
  bool new_window = true;
  // The rules of the policy as the config writes them (0206): whose page
  // may use a permission or import a module.
  std::vector<PolicyRule> policy_rule_li;
  // The same rules, compiled once by the engine at the end of the load. With
  // no rule it allows nothing. Nothing where the config is wrong.
  std::unique_ptr<Policy> policy;
  // The test mode: what a page logs goes to the standard output, and a
  // window out of sight is not throttled. The scripts of the tests read the
  // pages that way.
  bool test = false;
  // The plugins to load, the scheme the pages import them by, and the
  // origins allowed to (0302). Read here, used from that card on.
  std::vector<std::string> plugin_li;
  std::string plugin_scheme = "web0";
  std::vector<std::string> origin_li;
};

// The command line as the process got it, switches and arguments in their
// order. main() gives it before anything else runs: `base::CommandLine`
// keeps the switches apart from the arguments, and the config reads what
// stood right after a switch.
void SetArgv(int argc, const char* const* argv);

// The config of the command line over the one of its file: the one the
// switch names, else `client.json` beside the executable where there is one.
// `error` says what went wrong; the rest is not to be read then.
Config LoadConfig(const base::CommandLine& command_line);

// The config of the process: the one of the startup, set once before
// anything of the client runs.
void SetConfig(Config config);
const Config& GetConfig();

}  // namespace web0

#endif  // WEB0_CLIENT_CONFIG_H_
