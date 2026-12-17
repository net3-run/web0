// The one entry of the engine (1401): the executable, the library and the
// static archive all come through `web0_engine_run`, so the startup is
// written once. What is its own here is the check of the cfg, the sandbox
// of a child process on macOS, and the plugins the cfg brings: the rest is
// the startup of //content, led by web0::ContentMainDelegate. The two
// exports answer at the global scope, the way the boundary names them.

// The engine is the side that defines the two exports: the define keeps the
// declaration of the boundary in the voice of the defining side, which on
// Windows makes the two dllexport instead of dllimport.
#define WEB0_ENGINE_IMPL
#include "web0/include/web0_engine.h"

#include <string>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/no_destructor.h"
#include "build/build_config.h"
#include "content/public/app/content_main.h"
#include "web0/client/config.h"
#include "web0/client/content_main_delegate.h"
#include "web0/plugin/plugin_host.h"

#if BUILDFLAG(IS_MAC)
#include <unistd.h>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "sandbox/mac/seatbelt_exec.h"
#endif

namespace web0 {

namespace {

// The answers of `web0_engine_run` beside the exit code of the application,
// as the header of the boundary has them.
constexpr int kEngineOk = 0;
constexpr int kEngineCfg = 2;
constexpr int kEngineStart = 3;

// The plugins of the cfg, into the table of the host before the first
// window (1401). The paths load the way `loadPlugin` loads (0302), the
// static entries join without a library; both leave the table complete
// before the startup script reads it, and a `loadPlugin` of the same name
// finds what is here and loads no library again. The two lists are checked
// all the way before anything joins the table: a cfg that is not one to
// run answers kEngineCfg with no half of itself in the table.
int RegisterEnginePluginLi(const web0_engine_cfg_t& cfg) {
  for (size_t at = 0; at < cfg.static_plugin_len; ++at) {
    const web0_engine_plugin_t& plugin =
        UNSAFE_BUFFERS(cfg.static_plugin_li[at]);
    if (!plugin.name || plugin.name[0] == '\0' || !plugin.entry) {
      return kEngineCfg;
    }
  }
  std::vector<std::string> path_li;
  path_li.reserve(cfg.plugin_path_len);
  for (size_t at = 0; at < cfg.plugin_path_len; ++at) {
    const char* path = UNSAFE_BUFFERS(cfg.plugin_path_li[at]);
    if (!path || path[0] == '\0') {
      return kEngineCfg;
    }
    path_li.emplace_back(path);
  }
  // The lists hold: the static entries join first, under the lock the two
  // kinds of registration share, and one load takes the paths. A plugin
  // that is in the table already is skipped by name.
  for (size_t at = 0; at < cfg.static_plugin_len; ++at) {
    const web0_engine_plugin_t& plugin =
        UNSAFE_BUFFERS(cfg.static_plugin_li[at]);
    PluginHost::Get().LoadStatic(plugin.name, plugin.entry);
  }
  if (!path_li.empty()) {
    PluginHost::Get().Load(path_li, base::FilePath());
  }
  return kEngineOk;
}

}  // namespace

}  // namespace web0

int web0_engine_run(const web0_engine_cfg_t* cfg) {
  if (!cfg || !cfg->argv || cfg->argc < 1 || !cfg->argv[0]) {
    return web0::kEngineCfg;
  }
#if BUILDFLAG(IS_MAC)
  // A child process of a sandboxed type receives its profile from the parent
  // through a pipe, and is in the sandbox before anything of //content runs:
  // ContentMainRunnerImpl::Initialize() checks for it.
  base::FilePath exe_path;
  if (!base::PathService::Get(base::FILE_EXE, &exe_path)) {
    // By hand, not CHECK(): an official build stops a CHECK without a
    // word, and the boundary answers with a code instead.
    base::WriteFileDescriptor(
        STDERR_FILENO, "web0: the path of the executable is not found\n");
    return web0::kEngineStart;
  }
  sandbox::SeatbeltExecServer::CreateFromArgumentsResult seatbelt =
      sandbox::SeatbeltExecServer::CreateFromArguments(
          exe_path.value().c_str(), cfg->argc,
          const_cast<const char**>(cfg->argv));
  if (seatbelt.sandbox_required &&
      (!seatbelt.server || !seatbelt.server->InitializeSandbox())) {
    base::WriteFileDescriptor(
        STDERR_FILENO,
        "web0: the sandbox of a child process was not entered\n");
    return web0::kEngineStart;
  }
#endif

  // The static plugins and the libraries of the cfg, before the first
  // window: the table of the host does not move once a page runs (1401).
  const int registered = web0::RegisterEnginePluginLi(*cfg);
  if (registered != web0::kEngineOk) {
    return registered;
  }

  // Before anything reads the command line: the config takes what stood
  // right after a switch off the arguments as they came.
  web0::SetArgv(cfg->argc, cfg->argv);
  web0::ContentMainDelegate delegate;
  content::ContentMainParams startup(&delegate);
  startup.argc = cfg->argc;
  startup.argv = const_cast<const char**>(cfg->argv);
  return content::ContentMain(std::move(startup));
}

const char* web0_engine_version() {
  // One string of the process: the caller of the boundary reads it as long
  // as it likes, so it never goes away.
  static const base::NoDestructor<std::string> version(web0::ClientVersion());
  return version->c_str();
}
