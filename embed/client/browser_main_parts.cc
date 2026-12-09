#include "web0/client/browser_main_parts.h"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "content/public/browser/render_process_host.h"
#include "ui/display/screen.h"
#include "url/gurl.h"
#include "url/url_constants.h"
#include "web0/client/clipboard.h"
#include "web0/client/config.h"
#include "web0/client/file_dialog.h"
#include "web0/client/profile.h"

#if BUILDFLAG(IS_MAC)
#include "web0/platform/mac/application_mac.h"
#include "web0/platform/mac/menu_mac.h"
#endif

namespace web0 {

namespace {

// The one browser main parts of the process, from its startup to its
// shutdown: the quit of the application reaches it from anywhere.
BrowserMainParts*& Parts() {
  static BrowserMainParts* parts = nullptr;
  return parts;
}

// The render process hosts alive. Single process keeps it at one: every
// window shares it.
size_t HostCount() {
  size_t count = 0;
  for (auto it = content::RenderProcessHost::AllHostsIterator(); !it.IsAtEnd();
       it.Advance()) {
    ++count;
  }
  return count;
}

}  // namespace

BrowserMainParts::BrowserMainParts() {
  Parts() = this;
}

BrowserMainParts::~BrowserMainParts() {
  Parts() = nullptr;
}

// static
void BrowserMainParts::RequestQuit() {
  if (!Parts()) {
    return;
  }
  for (const auto& window : Parts()->window_li_) {
    window->Close();
  }
}

void BrowserMainParts::PreCreateMainMessageLoop() {
#if BUILDFLAG(IS_MAC)
  // The menu bar is what gives ⌘Q, ⌘W and the rest to the pages.
  BuildMainMenu();
#endif
}

int BrowserMainParts::PreMainMessageLoopRun() {
  // The clipboard of the pages, before the first of them and before the
  // first use: the one of the system, or one in memory.
  InstallClipboard();
  // Every file dialog of the process goes through the client from here on.
  InstallFileDialog();

  // The displays are read from the first WebContents on.
  screen_ = std::make_unique<display::ScopedNativeScreen>();
  profile_ = std::make_unique<Profile>();

  // A window for every page the command line or the config names. With none,
  // one window on an empty page: the client is there to be seen.
  const Config& config = GetConfig();
  if (config.start_li.empty()) {
    window_li_.push_back(Window::Create(
        profile_.get(), GURL(url::kAboutBlankURL), config.window, this));
  } else {
    for (const GURL& url : config.start_li) {
      window_li_.push_back(
          Window::Create(profile_.get(), url, config.window, this));
    }
  }
  return 0;
}

void BrowserMainParts::WillRunMainMessageLoop(
    std::unique_ptr<base::RunLoop>& run_loop) {
  quit_ = run_loop->QuitClosure();
#if BUILDFLAG(IS_MAC)
  // The quit of the application closes the windows: the loop ends by itself.
  SetQuitHandler(base::BindRepeating(&BrowserMainParts::RequestQuit));
#endif
}

void BrowserMainParts::WindowOpened(std::unique_ptr<Window> window) {
  window_li_.push_back(std::move(window));
}

void BrowserMainParts::WindowClosed(Window* window) {
  // The call comes from inside the close of the native window: the page is
  // let go on the next turn of the loop, not under the call that closed it.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&BrowserMainParts::WindowDrop,
                                base::Unretained(this), window));
}

void BrowserMainParts::WindowDrop(Window* window) {
  std::erase_if(window_li_,
                [window](const auto& owned) { return owned.get() == window; });
  // Single process: the windows that are left share one host. More means a
  // window took one of its own, and the exit order of the client does not
  // hold.
  const size_t host_count = HostCount();
  LOG(INFO) << "web0: a window closed, " << host_count
            << " render process host alive, " << window_li_.size()
            << " window(s) left";
  LOG_IF(ERROR, host_count > 1) << "web0: single process, and " << host_count
                                << " render process hosts are alive";
  // The last window is gone: the loop ends, and //content shuts down.
  if (window_li_.empty() && quit_) {
    std::move(quit_).Run();
  }
}

void BrowserMainParts::PostMainMessageLoopRun() {
  // The application can quit with its windows open. The pages go first,
  // their host after them.
#if BUILDFLAG(IS_MAC)
  // Before the windows go: nothing is left to quit from while they do.
  SetQuitHandler(base::RepeatingClosure());
#endif
  window_li_.clear();
  // Its loop is over: the closure would not reach it.
  quit_.Reset();

  // The pages are gone before the shutdown of //content (0202): the host
  // they shared went with the last of them, or is about to.
  LOG(INFO) << "web0: the last window is gone, " << HostCount()
            << " render process host left";

  profile_.reset();
  screen_.reset();
}

}  // namespace web0
