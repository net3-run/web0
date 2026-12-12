// The entry of the client. What is its own is a few lines: the rest is the
// startup of //content, led by web0::ContentMainDelegate.

#include "build/build_config.h"

#if BUILDFLAG(IS_MAC)
#include <unistd.h>

#include <cstdlib>
#include <utility>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "sandbox/mac/seatbelt_exec.h"
#endif

#include "content/public/app/content_main.h"
#include "web0/client/config.h"
#include "web0/client/content_main_delegate.h"

// PartitionAlloc becomes the default malloc zone on its own, in a static
// constructor of priority 0. EarlyMallocZoneRegistration() is for a launcher
// that links nothing and loads the engine later: here the zone is already
// there when main() runs, and the call aborts on it.
int main(int argc, const char** argv) {
#if BUILDFLAG(IS_MAC)
  // A child process of a sandboxed type receives its profile from the parent
  // through a pipe, and is in the sandbox before anything of //content runs:
  // ContentMainRunnerImpl::Initialize() checks for it.
  base::FilePath exe_path;
  if (!base::PathService::Get(base::FILE_EXE, &exe_path)) {
    // By hand, as the sandbox below: logging is not up yet, and an official
    // build stops a CHECK without a word.
    base::WriteFileDescriptor(
        STDERR_FILENO, "web0: the path of the executable is not found\n");
    std::abort();
  }
  sandbox::SeatbeltExecServer::CreateFromArgumentsResult seatbelt =
      sandbox::SeatbeltExecServer::CreateFromArguments(exe_path.value().c_str(),
                                                       argc, argv);
  if (seatbelt.sandbox_required &&
      (!seatbelt.server || !seatbelt.server->InitializeSandbox())) {
    // By hand, not CHECK(): logging is not up yet, and an official build
    // stops a CHECK without a word.
    base::WriteFileDescriptor(
        STDERR_FILENO,
        "web0: the sandbox of a child process was not entered\n");
    std::abort();
  }
#endif

  // Before anything reads the command line: the config takes what stood
  // right after a switch off the arguments as they came.
  web0::SetArgv(argc, argv);
  web0::ContentMainDelegate delegate;
  content::ContentMainParams startup(&delegate);
  startup.argc = argc;
  startup.argv = argv;
  return content::ContentMain(std::move(startup));
}
