#include "web0/client/content_main_delegate.h"

#include <cstdio>
#include <optional>
#include <utility>

#include "build/build_config.h"

#if BUILDFLAG(IS_APPLE)
#include "base/apple/foundation_util.h"
#else
#include "base/base_paths.h"
#include "base/path_service.h"
#endif

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/logging.h"
#include "content/public/browser/content_browser_client.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/common/content_switches.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_switches.h"
#include "web0/client/browser_client.h"
#include "web0/client/config.h"
#include "web0/client/content_client.h"
#include "web0/client/renderer_client.h"

#if BUILDFLAG(IS_MAC)
#include "web0/platform/mac/application_mac.h"
#endif

namespace web0 {
namespace {

// The pak of the client, the output of repack("pak") in BUILD.gn.
constexpr char kPakName[] = "web0.pak";

// Where the pak is: in the bundle on Apple platforms, beside the executable
// elsewhere. Empty when there is none.
base::FilePath PakPath() {
#if BUILDFLAG(IS_APPLE)
  return base::apple::PathForFrameworkBundleResource(kPakName);
#else
  base::FilePath dir;
  if (!base::PathService::Get(base::DIR_ASSETS, &dir)) {
    return base::FilePath();
  }
  return dir.AppendASCII(kPakName);
#endif
}

}  // namespace

ContentMainDelegate::ContentMainDelegate() = default;

ContentMainDelegate::~ContentMainDelegate() = default;

content::ContentClient* ContentMainDelegate::CreateContentClient() {
  content_client_ = std::make_unique<ContentClient>();
  return content_client_.get();
}

content::ContentRendererClient*
ContentMainDelegate::CreateContentRendererClient() {
  // In the one process this is called on the thread of the renderer, before
  // it locks the lists of Blink (0202).
  renderer_client_ = std::make_unique<RendererClient>();
  return renderer_client_.get();
}

std::optional<int> ContentMainDelegate::BasicStartupComplete() {
  // One process for everything (0202). //content creates its clients for
  // the GPU, the renderer and the utility process after this hook, and it
  // reads the switch off the command line to know that it is one process.
  base::CommandLine::ForCurrentProcess()->AppendSwitch(
      switches::kSingleProcess);
  return content::ContentMainDelegate::BasicStartupComplete();
}

void ContentMainDelegate::PreSandboxStartup() {
  // The resource bundle is read from the first thread on. //content has
  // loaded the ICU data and the snapshot of V8 before this hook.
  const base::FilePath pak = PakPath();
  if (pak.empty()) {
    // Not CHECK(): in an official build it stops without a word.
    LOG(FATAL) << "the client cannot find " << kPakName;
  }
  ui::ResourceBundle::InitSharedInstanceWithPakPath(pak);

  // The other half of the one process (0202). Upstream raises the flag on
  // its own in a build that is not the official desktop one, and places of
  // it go by the flag where others go by the switch. The browser client is
  // there by now: the call asks it for the locale of the application.
  content::RenderProcessHost::SetRunRendererInProcess(true);
}

std::optional<int> ContentMainDelegate::PreBrowserMain() {
  const std::optional<int> exit_code =
      content::ContentMainDelegate::PreBrowserMain();
  if (exit_code.has_value()) {
    return exit_code;
  }

  // The config of the process, for the browser process alone: the entry and
  // the switches of the command line. What went wrong ends the client here,
  // before a window is there to say it.
  Config config = LoadConfig(*base::CommandLine::ForCurrentProcess());
  if (!config.error.empty()) {
    fprintf(stderr, "web0: %s\n", config.error.c_str());
    return 2;
  }
  if (config.test) {
    // A window that opens on a space the user is not looking at counts as
    // occluded, and //content throttles the page until it draws nothing
    // (0202). A test reads what a real window draws: no throttling.
    base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
    command_line->AppendSwitch(
        switches::kDisableBackgroundingOccludedWindowsForTesting);
    command_line->AppendSwitch(switches::kDisableRendererBackgrounding);
  }
  SetConfig(std::move(config));

#if BUILDFLAG(IS_MAC)
  // The NSApplication of the process comes to be here, before the main
  // message loop makes its pump.
  RegisterApplication();
#endif
  return std::nullopt;
}

content::ContentBrowserClient*
ContentMainDelegate::CreateContentBrowserClient() {
  browser_client_ = std::make_unique<BrowserClient>();
  return browser_client_.get();
}

}  // namespace web0
