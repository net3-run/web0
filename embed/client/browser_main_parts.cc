#include "web0/client/browser_main_parts.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "content/public/browser/render_process_host.h"
#include "net/base/filename_util.h"
#include "ui/display/screen.h"
#include "url/gurl.h"
#include "url/url_constants.h"
#include "web0/client/profile.h"

#if BUILDFLAG(IS_MAC)
#include "web0/platform/mac/application_mac.h"
#endif

namespace web0 {

namespace {

// The one browser main parts of the process, from its startup to its
// shutdown: the quit of the application reaches it from anywhere.
BrowserMainParts*& Parts() {
  static BrowserMainParts* parts = nullptr;
  return parts;
}

// What a positional argument of the command line names: a URL as it stands,
// a file otherwise, taken from the working directory. An invalid URL when
// the argument names neither.
GURL UrlOf(const std::string& arg) {
  const GURL url(arg);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  const std::optional<base::FilePath> path =
      base::MakeAbsoluteFilePathNoResolveSymbolicLinks(
          base::FilePath::FromUTF8Unsafe(arg));
  return path ? net::FilePathToFileURL(*path) : GURL();
}

// The render process hosts alive. Single process keeps it at one: every
// window shares it.
size_t HostCount() {
  size_t count = 0;
  for (auto it = content::RenderProcessHost::AllHostsIterator();
       !it.IsAtEnd(); it.Advance()) {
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

int BrowserMainParts::PreMainMessageLoopRun() {
  // The displays are read from the first WebContents on.
  screen_ = std::make_unique<display::ScopedNativeScreen>();
  profile_ = std::make_unique<Profile>();

  // Every positional argument of the command line is a page to open. With
  // none, one window on an empty page: the client is there to be seen.
  std::vector<GURL> url_li;
  for (const std::string& arg :
       base::CommandLine::ForCurrentProcess()->GetArgs()) {
    const GURL url = UrlOf(arg);
    if (!url.is_valid()) {
      LOG(WARNING) << "web0: the argument names neither a URL nor a file: "
                   << arg;
      continue;
    }
    url_li.push_back(url);
  }
  if (url_li.empty()) {
    url_li.emplace_back(url::kAboutBlankURL);
  }
  for (const GURL& url : url_li) {
    window_li_.push_back(Window::Create(profile_.get(), url, this));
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
  LOG_IF(ERROR, host_count > 1)
      << "web0: single process, and " << host_count
      << " render process hosts are alive";
  // The last window is gone: the loop ends, and //content shuts down.
  if (window_li_.empty() && quit_) {
    std::move(quit_).Run();
  }
}

void BrowserMainParts::PostMainMessageLoopRun() {
  // The application can quit with its windows open. The pages go first,
  // their host after them.
  window_li_.clear();
#if BUILDFLAG(IS_MAC)
  SetQuitHandler(base::RepeatingClosure());
#endif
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
