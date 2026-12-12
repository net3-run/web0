#include "web0/client/browser_main_parts.h"

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/process/process.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/render_process_host.h"
#include "ui/display/screen.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"
#include "web0/plugin/cap.h"
#include "web0/client/clipboard.h"
#include "web0/client/config.h"
#include "web0/client/security.h"
#include "web0/client/file_dialog.h"
#include "web0/client/host/host_thread.h"
#include "web0/client/host/prewarm.h"
#include "web0/client/profile.h"
#include "web0/client/site.h"
#include "web0/client/window.h"
#include "web0/client/window_create.h"
#include "web0/plugin/plugin_host.h"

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
  if (host_ui_) {
    // A shutdown that did not pass the loop's end still lets the service go
    // of this UI side.
    host_ui_->Stop();
  }
  Parts() = nullptr;
}

// static
WindowManager* BrowserMainParts::WindowTable() {
  return Parts() ? Parts()->window_mgr_.get() : nullptr;
}

// static
void BrowserMainParts::RequestQuit() {
  BrowserMainParts* parts = Parts();
  if (!parts || parts->quitting_) {
    return;
  }
  // The quit of the application runs the full exit flow, `before_quit`
  // included, however it was asked for (1604). The script hears of the
  // windows first, as it does when the last one closed.
  parts->DeliverAllWindowsClosed(base::BindPostTaskToCurrentDefault(
      base::BindOnce(&BrowserMainParts::RequestQuitOnUi, parts->weak_self_)));
}

void BrowserMainParts::RequestQuitOnUi() {
  BeginExit(std::nullopt, /*ask=*/true);
}

void BrowserMainParts::PreCreateMainMessageLoop() {
#if BUILDFLAG(IS_MAC)
  // The menu bar is what gives ⌘Q, ⌘W and the rest to the pages.
  BuildMainMenu();
#endif
}

int BrowserMainParts::PreMainMessageLoopRun() {
  weak_self_ = weak_factory_.GetWeakPtr();
  // The clipboard of the pages, before the first of them and before the
  // first use: the one of the system, or one in memory.
  InstallClipboard();
  // Every file dialog of the process goes through the client from here on.
  InstallFileDialog();

  // The displays are read from the first WebContents on.
  screen_ = std::make_unique<display::ScopedNativeScreen>();
  profile_ = std::make_unique<Profile>();
  // The windows of the client, one manager for the one UI thread. It is
  // there before the first window, and the startup script opens through it.
  window_mgr_ = std::make_unique<WindowManager>(profile_.get(), this);
  // The plugin calls that name a window come here, on this one UI thread
  // (1302). The hub is up before the first context, and it publishes the
  // capability snapshot the plugins read at once.
  host_ui_ = base::MakeRefCounted<HostServiceUi>(window_mgr_.get());
  host_ui_->Start();

  // No plugin loads here: the startup script declares the ones the process
  // takes with `loadPlugin` of `web0:app` before its first window (1606).

  // The startup script is the entry: no window exists until it opens one.
  // V8 belongs to the renderer, so the renderer starts first (1601).
  prewarm_ = std::make_unique<host::Prewarm>(
      profile_.get(), base::BindOnce(&BrowserMainParts::StartHost,
                                     weak_factory_.GetWeakPtr()));
  if (prewarm_->failed()) {
    LOG(ERROR) << "web0: the renderer of the host did not start";
    exit_code_ = 1;
    quit_requested_ = true;
  }
  return 0;
}

void BrowserMainParts::WillRunMainMessageLoop(
    std::unique_ptr<base::RunLoop>& run_loop) {
  quit_ = run_loop->QuitClosure();
  if (quit_requested_) {
    std::move(quit_).Run();
  }
#if BUILDFLAG(IS_MAC)
  // The quit of the application closes the windows: the loop ends by itself.
  SetQuitHandler(base::BindRepeating(&BrowserMainParts::RequestQuit));
#endif
}

void BrowserMainParts::WindowClosed(const WindowHandle& window) {
  // The manager let the window go before it says so: what the subscriptions
  // of the plugins hear is a window that is gone (1302).
  if (host_ui_) {
    host_ui_->OnWindowClosed(window);
  }
  // Single process: the windows that are left share one host. More means a
  // window took one of its own, and the exit order of the client does not
  // hold.
  const size_t host_count = HostCount();
  LOG(INFO) << "web0: a window closed, " << host_count
            << " render process host alive, " << window_mgr_->Count()
            << " window(s) left";
  LOG_IF(ERROR, host_count > 1) << "web0: single process, and " << host_count
                                << " render process hosts are alive";
}

void BrowserMainParts::AllWindowsClosed() {
  // 1604: the script hears of the last window first, and the keep-alive
  // decides with it. While the exit flow of the application is under way the
  // windows close for it, and nothing starts a second flow.
  if (!quitting_) {
    DeliverAllWindowsClosed(base::BindPostTaskToCurrentDefault(
        base::BindOnce(&BrowserMainParts::AfterAllWindowsClosed,
                       weak_self_)));
    return;
  }
  AfterAllWindowsClosed();
}

void BrowserMainParts::DeliverAllWindowsClosed(base::OnceClosure done) {
  if (AppEvents::Get().HasSubscriber(AppEventKind::kWindowAllClosed)) {
    AppEventPayload payload;
    payload.kind = AppEventKind::kWindowAllClosed;
    // The callbacks run on the host thread; the closure comes home to the UI
    // thread once the last of them returned.
    AppEvents::Get().Deliver(
        payload, base::BindPostTaskToCurrentDefault(std::move(done)));
    return;
  }
  std::move(done).Run();
}

void BrowserMainParts::AfterAllWindowsClosed() {
  // The windows that the exit flow itself closed end the loop here.
  if (quitting_) {
    Quit();
    return;
  }
  MaybeExitOnIdle();
}

void BrowserMainParts::MaybeExitOnIdle() {
  // A tray icon, or the script itself, keeps the application alive: nothing
  // quits until its sources are gone (1604). A window that is there keeps it
  // too, and the exit flow that is under way finishes on its own.
  if (quitting_) {
    return;
  }
  if (window_mgr_ && !window_mgr_->empty()) {
    return;
  }
  if (ProcessKeepAlive().Any()) {
    LOG(INFO) << "web0: the app stays without a window: a keep-alive source "
                 "is there";
    return;
  }
  BeginExit(std::nullopt, /*ask=*/true);
}

void BrowserMainParts::WindowEvent(const WindowEventInfo& event) {
  // The plugin subscriptions hear the event here, and the windows that stay
  // in step with it (1302).
  if (host_ui_) {
    host_ui_->OnWindowEvent(event);
  }
  // The app hears of a page that stopped answering too, with its window in
  // hand: the script may close it, or leave it be. Without a subscriber the
  // client is what 0204 left it (1604).
  if (event.kind == WindowEventKind::kUnresponsive &&
      AppEvents::Get().HasSubscriber(AppEventKind::kUnresponsive)) {
    AppEventPayload payload;
    payload.kind = AppEventKind::kUnresponsive;
    payload.window_id = event.window.id;
    payload.generation = event.window.generation;
    AppEvents::Get().Deliver(payload);
  }
}

bool BrowserMainParts::WindowCloseRequested(Window* window) {
  // The ask of the close goes to the subscribers of the page through the
  // hub, and the answer comes back on this thread, where the window is.
  // Nothing prevents a close where the hub is gone (1303).
  if (!host_ui_) {
    return true;
  }
  const int64_t id = window->id();
  const uint32_t generation = window->generation();
  return host_ui_->RequestClose(
      id, base::BindPostTaskToCurrentDefault(base::BindOnce(
              &BrowserMainParts::CloseDecidedOnUi, weak_self_, id, generation)));
}

void BrowserMainParts::CloseDecidedOnUi(int64_t id, uint32_t generation,
                                        bool allowed) {
  if (window_mgr_) {
    window_mgr_->CloseDecided(id, generation, allowed);
  }
}

void BrowserMainParts::StartHost() {
  if (!prewarm_ || !prewarm_->ready()) {
    LOG(ERROR) << "web0: the renderer of the host did not become ready";
    exit_code_ = 1;
    Quit();
    return;
  }
  const Config& config = GetConfig();
  if (!config.site) {
    LOG(ERROR) << "web0: no site for the startup script";
    exit_code_ = 1;
    Quit();
    return;
  }
  // The services outlive nothing: a call that arrives while the client shuts
  // down is dropped by the weak pointer, and the script hears why. The script
  // runs on the host thread: there the pointer is only asked whether it may
  // still be valid, the one question of it that is safe off its sequence.
  const base::WeakPtr<BrowserMainParts> self = weak_self_;
  host::HostServices services;
  services.open_window = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts,
         const host::OpenWindowOptions& ask, host::OpenWindowCallback done) {
        if (!parts.MaybeValid()) {
          std::move(done).Run(host::OpenWindowResult{0, 1, "the client is closing"});
          return;
        }
        // The window is made on the UI thread, and the closure comes back to
        // the host thread.
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE,
            base::BindOnce(
                &BrowserMainParts::OpenWindowOnUi, parts, ask,
                base::BindPostTask(
                    base::SequencedTaskRunner::GetCurrentDefault(),
                    std::move(done))));
      },
      self);
  services.load_plugin = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts,
         const std::vector<std::string>& name_li,
         host::LoadPluginCallback done) {
        if (!parts.MaybeValid()) {
          std::move(done).Run(host::PluginLoadResult{"the client is closing"});
          return;
        }
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE,
            base::BindOnce(
                &BrowserMainParts::LoadPluginOnUi, parts, name_li,
                base::BindPostTask(
                    base::SequencedTaskRunner::GetCurrentDefault(),
                    std::move(done))));
      },
      self);
  services.update_name = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts, const std::string& name) {
        if (!parts.MaybeValid()) {
          return;
        }
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE,
            base::BindOnce(&BrowserMainParts::UpdateNameOnUi, parts, name));
      },
      self);
  // The lifecycle calls of `web0:app` (1604): the keep-alive, the exit, and
  // the answer for a `new_window` ask. One call each, on the UI thread,
  // where the windows and the keep-alive live.
  services.keep_alive = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts, bool on) {
        if (!parts.MaybeValid()) {
          return;
        }
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE,
            base::BindOnce(&BrowserMainParts::KeepAliveOnUi, parts, on));
      },
      self);
  services.exit_app = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts, int code) {
        if (!parts.MaybeValid()) {
          return;
        }
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE, base::BindOnce(&BrowserMainParts::ExitOnUi, parts, code));
      },
      self);
  services.new_window_answer = base::BindRepeating(
      [](base::WeakPtr<BrowserMainParts> parts, uint64_t request, bool open,
         const host::OpenWindowOptions& ask) {
        if (!parts.MaybeValid()) {
          return;
        }
        content::GetUIThreadTaskRunner({})->PostTask(
            FROM_HERE,
            base::BindOnce(&BrowserMainParts::NewWindowAnswerOnUi, parts,
                           request, open, ask));
      },
      self);
  host_ = std::make_unique<host::HostThread>(
      config.site.get(), config.start_script, config.arg_li,
      // The script ends on its own thread: the way back is made here, where
      // the weak pointer was, and is looked at once the call is on the UI
      // thread again.
      base::BindPostTask(content::GetUIThreadTaskRunner({}),
                         base::BindOnce(&BrowserMainParts::HostDoneOnUi,
                                        weak_factory_.GetWeakPtr())),
      config.test, std::move(services));
  if (!host_->StartHost()) {
    exit_code_ = 1;
    Quit();
  }
}

void BrowserMainParts::HostDoneOnUi(bool ok, std::string error) {
  if (!ok) {
    // The entry failed: the process says so, as 1601 has it. No
    // `before_quit` goes out for a script that never ran, and the windows it
    // opened before it failed close with the exit (1604).
    LOG(ERROR) << "web0: the startup script failed: " << error;
    BeginExit(1, /*ask=*/false);
    return;
  }
  // A script that opened no window leaves the app nothing to show; a
  // keep-alive source or a window that is there keeps it, as after any last
  // window (1604).
  MaybeExitOnIdle();
}

void BrowserMainParts::Quit() {
  // The startup script goes before //content shuts the in-process renderer
  // down; PostMainMessageLoopRun is already after that step (1601).
  StopHostOnce();
  if (quit_) {
    std::move(quit_).Run();
  } else {
    quit_requested_ = true;
  }
}

void BrowserMainParts::OpenWindowOnUi(const host::OpenWindowOptions& ask,
                                      host::OpenWindowCallback done) {
  host::OpenWindowResult result;
  if (!window_mgr_) {
    result.error = "the client is closing";
    std::move(done).Run(std::move(result));
    return;
  }
  const GURL url = WindowUrlOf(ask.url, ask.trust);
  if (!url.is_valid()) {
    result.error = ask.trust == WindowTrust::kWeb
                       ? "the url of a web window must be absolute"
                       : "the url of the window is not valid";
    std::move(done).Run(std::move(result));
    return;
  }
  // What a caller with the window in hand may do with it (1602). An
  // application page gets `win:read` and `win:write` unless the script
  // grants a set of its own; a web window gets nothing.
  WindowCreateAsk create;
  create.cap = ask.trust == WindowTrust::kWeb ? kNoCap : AppPageCap();
  if (ask.trust == WindowTrust::kApp && ask.cap_li) {
    std::string cap_error;
    if (!ParseCapLi(*ask.cap_li, &create.cap, &cap_error)) {
      result.error = cap_error;
      std::move(done).Run(std::move(result));
      return;
    }
  }
  // One ask, one check: the same core the window_create ABI entry goes
  // through, with the preset and the switches of the script (1303).
  create.url = url;
  create.trust = ask.trust;
  create.nav = ask.nav;
  create.caller_cap = ask.caller_cap;
  create.caller_is_host = ask.caller_is_host;
  if (ask.size) {
    create.size = *ask.size;
  }
  create.mode = ask.mode;
  create.shape = ask.shape;
  create.shape_have = ask.shape_have;
  create.skip_taskbar = ask.skip_taskbar;
  create.min_size = ask.min_size;
  create.max_size = ask.max_size;
  create.origin = ask.origin;
  create.origin_have = ask.origin_have;
  create.center = ask.center;
  create.title = ask.title;
  create.title_have = ask.title_have;
  create.background = ask.background;
  create.background_have = ask.background_have;
  create.show = ask.show;
  create.parent = ask.parent;
  web0_pl_status_t status = WEB0_PL_OK;
  Window* window =
      CreateWindowChecked(window_mgr_.get(), create, &result.error, &status);
  if (window) {
    result.id = window->id();
    result.generation = window->generation();
  }
  std::move(done).Run(std::move(result));
}

void BrowserMainParts::LoadPluginOnUi(
    const std::vector<std::string>& name_li,
    host::LoadPluginCallback done) {
  if (!window_mgr_) {
    std::move(done).Run(host::PluginLoadResult{"the client is closing"});
    return;
  }
  // 0302 skips a plugin that is missing or refuses the host, with a line in
  // the log: the call itself still finishes.
  PluginHost::Get().Load(name_li, GetConfig().entry_dir);
  std::move(done).Run(host::PluginLoadResult{});
}

void BrowserMainParts::UpdateNameOnUi(const std::string& name) {
  SetClientName(name);
#if BUILDFLAG(IS_MAC)
  BuildMainMenu();
#endif
}

void BrowserMainParts::BeginExit(std::optional<int> code, bool ask) {
  // The code the script names lands even while an exit flow is under way: a
  // second `exit(3)` during `before_quit` must not go out as the old code.
  if (code) {
    exit_code_ = *code;
  }
  // One flow at a time: a second ask of the exit, while the windows of the
  // first are closing, is nothing (1604).
  if (quitting_) {
    return;
  }
  quitting_ = true;
  // `exit(code)` is the word of the script itself: the windows close at
  // once, and no `before_quit` goes out. A quit of the user, and a window
  // count that fell to zero, ask the script first, where it subscribed and
  // the runtime is up (1604).
  if (ask && host_ &&
      AppEvents::Get().HasSubscriber(AppEventKind::kBeforeQuit)) {
    const uint64_t request = AppEvents::Get().OpenAsk();
    quit_ask_ = request;
    AppEventPayload payload;
    payload.kind = AppEventKind::kBeforeQuit;
    payload.request = request;
    quit_timer_ = std::make_unique<base::OneShotTimer>();
    quit_timer_->Start(
        FROM_HERE, base::Seconds(2),
        base::BindOnce(&BrowserMainParts::QuitAskTimeoutOnUi, weak_self_));
    // The verdict comes back to this thread once every callback of the
    // script ran; the deadline may be there first, and the first verdict
    // wins. Nothing on this thread waits.
    AppEvents::Get().Deliver(
        payload, base::BindPostTaskToCurrentDefault(
                     base::BindOnce(&BrowserMainParts::QuitAskDoneOnUi,
                                    weak_self_)));
    return;
  }
  ContinueExit();
}

void BrowserMainParts::ContinueExit() {
  quit_ask_ = 0;
  quit_timer_.reset();
  // The windows close now, and the last of them reports back through
  // AllWindowsClosed, where the loop ends (1604). No window, nothing to
  // close: the loop ends from here.
  if (window_mgr_ && !window_mgr_->empty()) {
    window_mgr_->CloseAll();
    return;
  }
  Quit();
}

void BrowserMainParts::QuitAskDoneOnUi() {
  quit_timer_.reset();
  if (!quitting_ || quit_ask_ == 0) {
    return;
  }
  const std::optional<PendingAsk::State> state =
      AppEvents::Get().AskState(quit_ask_);
  AppEvents::Get().CloseAsk(quit_ask_);
  quit_ask_ = 0;
  if (state == PendingAsk::State::kBlocked) {
    // The script keeps the application. With the last window gone it goes on
    // without one: it may open another, or keep the app alive itself. No
    // exit starts from here; the next trigger asks again (1604).
    quitting_ = false;
    LOG(INFO) << "web0: the startup script holds the application";
    return;
  }
  // Nobody prevented it, and nobody answered: the exit goes on.
  ContinueExit();
}

void BrowserMainParts::QuitAskTimeoutOnUi() {
  quit_timer_.reset();
  if (!quitting_ || quit_ask_ == 0) {
    return;
  }
  // The deadline came first: the exit goes on, whatever the script does from
  // here. An answer that is already in, or on its way to this thread, named
  // a settled ask and changes nothing (1604).
  if (AppEvents::Get().TimeoutAsk(quit_ask_)) {
    AppEvents::Get().CloseAsk(quit_ask_);
    quit_ask_ = 0;
    ContinueExit();
  }
}

// static
void BrowserMainParts::AskNewWindow(Window* opener,
                                    const GURL& target_url,
                                    const std::string& frame_name,
                                    bool user_gesture,
                                    bool has_width,
                                    bool has_height,
                                    int width,
                                    int height) {
  BrowserMainParts* parts = Parts();
  if (!parts || !parts->host_) {
    LOG(INFO) << "web0: no startup script to answer the window for "
              << target_url.possibly_invalid_spec();
    return;
  }
  // One ask per request, each with its own id and its deadline of two
  // seconds; several asks may wait at once (1604). The page gets nothing
  // from its window.open; the window, where the script makes one, comes
  // later.
  const uint64_t request = AppEvents::Get().OpenAsk();
  AppEventPayload payload;
  payload.kind = AppEventKind::kNewWindow;
  payload.request = request;
  payload.window_id = opener ? opener->id() : 0;
  payload.generation = opener ? opener->generation() : 1;
  payload.text = target_url.possibly_invalid_spec();
  payload.name = frame_name;
  payload.user_gesture = user_gesture;
  payload.has_width = has_width;
  payload.has_height = has_height;
  payload.width = width;
  payload.height = height;
  parts->new_window_ask_li_.emplace(
      request, NewWindowAsk{target_url, opener ? opener->id() : 0});
  auto timer = std::make_unique<base::OneShotTimer>();
  timer->Start(
      FROM_HERE, base::Seconds(2),
      base::BindOnce(&BrowserMainParts::NewWindowTimeoutOnUi, parts->weak_self_,
                     request));
  parts->new_window_timer_li_.emplace(request, std::move(timer));
  LOG(INFO) << "web0: the window for " << target_url.possibly_invalid_spec()
            << " waits for the startup script";
  AppEvents::Get().Deliver(payload);
}

void BrowserMainParts::NewWindowAnswerOnUi(uint64_t request, bool open,
                                           const host::OpenWindowOptions& ask) {
  new_window_timer_li_.erase(request);
  const auto wanted = new_window_ask_li_.extract(request);
  const std::optional<PendingAsk::State> state =
      AppEvents::Get().AskState(request);
  AppEvents::Get().CloseAsk(request);
  if (!open || state != PendingAsk::State::kOpen || wanted.empty()) {
    // A refusal, or an answer that lost the race with the deadline: the page
    // gets nothing, as it did from its window.open (1604).
    LOG(INFO) << "web0: no window for "
              << (wanted.empty()
                      ? std::string()
                      : wanted.mapped().url.possibly_invalid_spec());
    return;
  }
  host::OpenWindowOptions opts = ask;
  // Where the script left the url out, the window loads the one the page
  // asked for (1604).
  if (opts.url.empty()) {
    opts.url = wanted.mapped().url.possibly_invalid_spec();
  }
  // The script speaks for the application: every capability, and the opener
  // above the window it makes, where it named none itself (1604). The same
  // road `open` of `web0:window` takes, with the same checks.
  opts.caller_is_host = true;
  opts.caller_cap = AllCap();
  if (opts.parent == 0) {
    opts.parent = wanted.mapped().opener_id;
  }
  OpenWindowOnUi(
      opts, base::BindOnce(
                [](const GURL& url, host::OpenWindowResult result) {
                  LOG_IF(WARNING, !result.error.empty())
                      << "web0: the window for " << url.possibly_invalid_spec()
                      << " was not made: " << result.error;
                },
                wanted.mapped().url));
}

void BrowserMainParts::NewWindowTimeoutOnUi(uint64_t request) {
  new_window_timer_li_.erase(request);
  const auto wanted = new_window_ask_li_.extract(request);
  // The deadline came first: the window is refused, whatever the script
  // answers from here (1604).
  AppEvents::Get().TimeoutAsk(request);
  AppEvents::Get().CloseAsk(request);
  LOG(INFO) << "web0: nobody answered the window for "
            << (wanted.empty()
                    ? std::string()
                    : wanted.mapped().url.possibly_invalid_spec())
            << " in time";
}

void BrowserMainParts::KeepAliveOnUi(bool on) {
  // One source of the script, counted once however often it calls (1604).
  if (on) {
    ProcessKeepAlive().Add(KeepAliveSource::kScript);
  } else {
    ProcessKeepAlive().Release(KeepAliveSource::kScript);
  }
  // The last source gone with no window left ends the app here: the close of
  // the last window happened while a source held it (1604).
  MaybeExitOnIdle();
}

void BrowserMainParts::ExitOnUi(int code) {
  // `exit(code)` closes the windows and quits, with the code as the script
  // gave it; no `before_quit` goes out (1604).
  BeginExit(code, /*ask=*/false);
}

void BrowserMainParts::StopHostOnce() {
  if (!host_) {
    return;
  }
  // The timeout path of StopHost ends the process itself.
  host_->StopHost(exit_code_);
  host_.reset();
  // The shutdown of the client rests on this line: the startup script is
  // joined here, before //content tears the in-process renderer and the rest
  // of the process down, in Quit as in PostMainMessageLoopRun (1601, 1604).
  LOG(INFO) << "web0: the host thread of the startup script is stopped";
}

void BrowserMainParts::PostMainMessageLoopRun() {
  // The application can quit with its windows open. The pages go first,
  // their host after them.
#if BUILDFLAG(IS_MAC)
  // Before the windows go: nothing is left to quit from while they do.
  SetQuitHandler(base::RepeatingClosure());
#endif
  // The plugin calls stop before the windows they name: nothing waits for a
  // UI thread that is going (1302).
  if (host_ui_) {
    host_ui_->Stop();
    host_ui_.reset();
  }
  window_mgr_.reset();
  // Its loop is over: the closure would not reach it.
  quit_.Reset();
  // The startup script goes after the pages and before the rest of the
  // process (1601).
  StopHostOnce();
  prewarm_.reset();

  // The pages are gone before the shutdown of //content (0202): the host
  // they shared went with the last of them, or is about to.
  LOG(INFO) << "web0: the last window is gone, " << HostCount()
            << " render process host left";

  profile_.reset();
  screen_.reset();

  // The script failed: the process says so. The loop is over and the host
  // is stopped; what is left of //content is not worth a second shutdown
  // path (1601).
  if (exit_code_ != 0) {
    base::Process::TerminateCurrentProcessImmediately(exit_code_);
  }
}

}  // namespace web0
