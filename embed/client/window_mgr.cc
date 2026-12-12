#include "web0/client/window_mgr.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/task/single_thread_task_runner.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"
#include "web0/client/config.h"
#include "web0/client/profile.h"
#include "web0/client/security.h"
#include "web0/client/window.h"
#include "web0/plugin/grant_table.h"

namespace web0 {

namespace {

// Whether the platform can make the window `opt` asks for. A shape it cannot
// make is refused, never quietly dropped (1301).
bool ShapeSupported(const WindowCapabilities& capabilities,
                    const NativeWindowOptions& opt) {
  const bool supported =
      (!opt.frameless || capabilities.frameless) &&
      (!opt.transparent || capabilities.transparent) &&
      (!opt.on_top || capabilities.on_top) &&
      (!opt.skip_taskbar || capabilities.skip_taskbar) &&
      (!opt.forward_mouse || capabilities.forward_mouse) &&
      (opt.accept_events || capabilities.ignore_mouse);
  if (!supported) {
    LOG(WARNING) << "web0: the platform cannot make the window it asked for";
  }
  return supported;
}

// What a web window looks like: always ordinary, whatever the config or the
// page asked for. The window is made so before anything loads, and the
// content of it never had a shape to lose (1301, 1304).
NativeWindowOptions OrdinaryShape(WindowTrust trust, NativeWindowOptions opt) {
  if (trust == WindowTrust::kWeb) {
    opt.frameless = false;
    opt.fullscreen = false;
    opt.transparent = false;
    opt.on_top = false;
    opt.skip_taskbar = false;
    opt.accept_events = true;
    opt.forward_mouse = false;
    opt.resizable = true;
  }
  // The sides of the least and the most size, and the size itself, inside
  // the range of the platform: a window that asked below the default least
  // keeps the size it asked for (1303).
  const WindowSizeRange range = WindowSizeRangeOf(opt.min_size, opt.max_size);
  opt.min_size = range.min;
  opt.max_size = range.max;
  opt.size = ClampWindowSize(opt.size, range.min, range.max);
  return opt;
}

// The kind of the manager an event of the native window is (1302). The two
// enumerations are one list of four, in the same order: the switch and the
// assertions say so, where a cast would only assume it.
WindowEventKind KindOf(NativeWindowEvent event) {
  static_assert(static_cast<int>(NativeWindowEvent::kMoved) ==
                    static_cast<int>(WindowEventKind::kMoved) &&
                static_cast<int>(NativeWindowEvent::kResized) ==
                    static_cast<int>(WindowEventKind::kResized) &&
                static_cast<int>(NativeWindowEvent::kFocused) ==
                    static_cast<int>(WindowEventKind::kFocused) &&
                static_cast<int>(NativeWindowEvent::kBlurred) ==
                    static_cast<int>(WindowEventKind::kBlurred),
                "the native events and the kinds of the manager disagree");
  switch (event) {
    case NativeWindowEvent::kMoved:
      return WindowEventKind::kMoved;
    case NativeWindowEvent::kResized:
      return WindowEventKind::kResized;
    case NativeWindowEvent::kFocused:
      return WindowEventKind::kFocused;
    case NativeWindowEvent::kBlurred:
      return WindowEventKind::kBlurred;
  }
}

// The origin of a caller, as the service named it: empty where the caller has
// no origin at all.
url::Origin OriginOf(const HostCaller& caller) {
  return caller.origin.empty() ? url::Origin()
                               : url::Origin::Create(GURL(caller.origin));
}

}  // namespace

WindowManager::WindowManager(Profile* profile, Observer* observer)
    : profile_(profile),
      observer_(observer),
      capabilities_(PlatformWindowCapabilities()) {}

WindowManager::~WindowManager() {
  // The windows go with the manager. Their native windows are let go without
  // telling anything, so this does not come back to a manager on its way out.
  window_li_.clear();
  frame_li_.clear();
  pending_frame_li_.clear();
  move_li_.clear();
  bounds_li_.clear();
  // The grants of the windows of the client go with it: no renderer reads a
  // window that is no more (1603).
  GrantReset();
}

bool WindowManager::Ready(WindowTrust trust,
                          CapSet* cap,
                          const NativeWindowOptions& opt,
                          NativeWindowOptions* shaped) const {
  if (!capabilities_.multi_window && !window_li_.empty()) {
    LOG(WARNING) << "web0: the platform has one window, and it is there";
    return false;
  }
  // A web window holds nothing, whatever the caller wrote: its page is not
  // the app's.
  if (trust == WindowTrust::kWeb) {
    *cap = kNoCap;
  }
  *shaped = OrdinaryShape(trust, opt);
  return ShapeSupported(capabilities_, *shaped);
}

Window* WindowManager::Add(std::unique_ptr<Window> window, Window* parent) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // From here on `name` and `loadPlugin` of `web0:app` are too late (1606).
  MarkWindowCreated();
  Window* raw = window.get();
  window_li_.emplace(raw->id(), std::move(window));
  if (parent) {
    // The child stays above its parent, and moves with it, where the
    // platform has windows that belong together (1303).
    parent->native()->AddChildWindow(raw->native());
  }
  return raw;
}

Window* WindowManager::Create(const GURL& url,
                              const NativeWindowOptions& opt,
                              WindowTrust trust,
                              CapSet cap,
                              NavPolicy nav) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  NativeWindowOptions shaped;
  if (!Ready(trust, &cap, opt, &shaped)) {
    return nullptr;
  }
  // The window the ask names as its parent must be there: a child without
  // its parent is refused, never quietly re-rooted (1303).
  Window* parent = nullptr;
  if (shaped.parent != 0) {
    parent = Find(shaped.parent);
    if (!parent) {
      LOG(WARNING) << "web0: the parent window " << shaped.parent
                   << " of the new window is not there";
      return nullptr;
    }
  }
  const int64_t id = next_id_++;
  Window* raw =
      Add(Window::Create(this, id, trust, cap, profile_, shaped, nav), parent);
  // The window is in the table before the first navigation starts, so the
  // navigation policy finds the window it belongs to (1602).
  raw->LoadUrl(url);
  return raw;
}

Window* WindowManager::Adopt(std::unique_ptr<content::WebContents> contents,
                             const NativeWindowOptions& opt,
                             WindowTrust trust,
                             CapSet cap,
                             NavPolicy nav) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  NativeWindowOptions shaped;
  if (!Ready(trust, &cap, opt, &shaped)) {
    return nullptr;
  }
  const int64_t id = next_id_++;
  return Add(Window::Adopt(this, id, trust, cap, std::move(contents), shaped,
                           nav),
             nullptr);
}

Window* WindowManager::Find(int64_t id) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const auto at = window_li_.find(id);
  return at == window_li_.end() ? nullptr : at->second.get();
}

Window* WindowManager::FindLive(int64_t id) const {
  Window* window = Find(id);
  return window && !window->is_closing() ? window : nullptr;
}

Window* WindowManager::FindByContents(content::WebContents* contents) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!contents) {
    return nullptr;
  }
  // The windows of a client are few, and this runs once per top level
  // navigation: a walk is enough.
  for (const auto& [id, window] : window_li_) {
    if (window->web_contents() == contents) {
      return window.get();
    }
  }
  return nullptr;
}

void WindowManager::Close(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (Window* window = Find(id)) {
    window->Close();
  }
}

void WindowManager::CloseAll() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // The native close reports back on later turns of the loop, and the map
  // changes then: the ids are taken first.
  std::vector<int64_t> id_li;
  id_li.reserve(window_li_.size());
  for (const auto& [id, window] : window_li_) {
    id_li.push_back(id);
  }
  for (const int64_t id : id_li) {
    Close(id);
  }
}

bool WindowManager::MoveTo(int64_t id, const gfx::Point& origin,
                           WriteDone done) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!capabilities_.move) {
    LOG(WARNING) << "web0: the platform cannot put a window where it is told";
    if (done) {
      std::move(done).Run(false, gfx::Rect());
    }
    return false;
  }
  if (!FindLive(id)) {
    if (done) {
      std::move(done).Run(false, gfx::Rect());
    }
    return false;
  }
  // A write already on its way to the UI thread keeps its turn: this one
  // replaces the value, and every waiter hears the one that lands.
  if (move_li_[id].Add(origin, std::move(done))) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&WindowManager::FlushMove,
                                  weak_factory_.GetWeakPtr(), id));
  }
  return true;
}

bool WindowManager::SetBounds(int64_t id, const gfx::Rect& bounds,
                              WriteDone done) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!FindLive(id)) {
    if (done) {
      std::move(done).Run(false, gfx::Rect());
    }
    return false;
  }
  if (bounds_li_[id].Add(bounds, std::move(done))) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&WindowManager::FlushBounds,
                                  weak_factory_.GetWeakPtr(), id));
  }
  return true;
}

void WindowManager::FlushMove(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const auto at = move_li_.find(id);
  if (at == move_li_.end()) {
    return;
  }
  const gfx::Point origin = at->second.value();
  // The turn goes to its waiters before the apply: a write that comes while
  // this one runs posts the next turn.
  std::vector<WindowWrite<gfx::Point>::Done> waiters = at->second.TakeWaiters();
  Window* window = FindLive(id);
  if (!window) {
    move_li_.erase(at);
    WindowWrite<gfx::Point>::Answer(std::move(waiters), false, gfx::Rect());
    return;
  }
  window->MoveTo(origin);
  // A turn nobody waits for reads no native window back.
  gfx::Rect landed;
  if (!waiters.empty()) {
    landed = window->content_bounds();
  }
  WindowWrite<gfx::Point>::Answer(std::move(waiters), true, landed);
}

void WindowManager::FlushBounds(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const auto at = bounds_li_.find(id);
  if (at == bounds_li_.end()) {
    return;
  }
  gfx::Rect bounds = at->second.value();
  std::vector<WindowWrite<gfx::Rect>::Done> waiters =
      at->second.TakeWaiters();
  Window* window = FindLive(id);
  if (!window) {
    bounds_li_.erase(at);
    WindowWrite<gfx::Rect>::Answer(std::move(waiters), false, gfx::Rect());
    return;
  }
  // The size stays in the range the ask named, the least and the most
  // included (1303). A platform that cannot put a window somewhere keeps the
  // origin it has: the size is the part of the write it takes.
  bounds.set_size(
      ClampWindowSize(bounds.size(), window->min_size(), window->max_size()));
  if (!capabilities_.move) {
    bounds.set_origin(window->content_bounds().origin());
  }
  window->SetContentBounds(bounds);
  // A turn nobody waits for reads no native window back.
  gfx::Rect landed;
  if (!waiters.empty()) {
    landed = window->content_bounds();
  }
  WindowWrite<gfx::Rect>::Answer(std::move(waiters), true, landed);
}

bool WindowManager::StartDrag(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!capabilities_.drag) {
    LOG(WARNING) << "web0: the platform has no system drag to start";
    return false;
  }
  Window* window = FindLive(id);
  return window && window->StartDrag();
}

bool WindowManager::SetIgnoreMouse(int64_t id, bool ignore, bool forward) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!capabilities_.ignore_mouse ||
      (forward && !capabilities_.forward_mouse)) {
    LOG(WARNING) << "web0: the platform cannot send the mouse below";
    return false;
  }
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->SetIgnoreMouse(ignore, forward);
  return true;
}

bool WindowManager::Show(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!capabilities_.show_hide) {
    return false;
  }
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Show();
  if (observer_) {
    observer_->WindowEvent(WindowEventInfo{
        WindowHandle{window->id(), window->generation()},
        WindowEventKind::kShown, StateOfWindow(*window)});
  }
  return true;
}

bool WindowManager::Hide(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!capabilities_.show_hide) {
    return false;
  }
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Hide();
  if (observer_) {
    observer_->WindowEvent(WindowEventInfo{
        WindowHandle{window->id(), window->generation()},
        WindowEventKind::kHidden, StateOfWindow(*window)});
  }
  return true;
}

bool WindowManager::SetShape(int64_t id, uint32_t shape, uint32_t shape_have) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  // The shape of a window is a capability of the platform: one it cannot
  // change once the window is there is refused, never quietly dropped.
  if (shape_have != 0 && !capabilities_.live_shape) {
    LOG(WARNING) << "web0: the platform cannot change the shape of a window "
                    "once it is there";
    return false;
  }
  window->SetShape(shape, shape_have);
  return true;
}

// The thin calls of 1303: one window, one native call. The events of a call
// come back through the window itself, as the notifications of the platform
// fire.
bool WindowManager::Focus(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Focus();
  return true;
}

bool WindowManager::Minimize(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Minimize();
  return true;
}

bool WindowManager::Maximize(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Maximize();
  return true;
}

bool WindowManager::Restore(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->Restore();
  return true;
}

bool WindowManager::SetTitle(int64_t id, const std::u16string& title) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    return false;
  }
  window->SetTitle(title);
  return true;
}

bool WindowManager::RequestClose(int64_t id) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = FindLive(id);
  if (!window) {
    // The window is gone, or is on its way out: the ask closes nothing, and
    // the close box may go on as if it had.
    return true;
  }
  if (observer_ && !observer_->WindowCloseRequested(window)) {
    // The ask went out to the close subscribers of the page: their answer
    // comes back through CloseDecided, on a later turn of the loop.
    return false;
  }
  window->Close();
  return true;
}

void WindowManager::CloseDecided(int64_t id, uint32_t generation,
                                 bool allowed) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  Window* window = Find(id);
  if (!window || window->generation() != generation || window->is_closing()) {
    // The window of the ask is gone, or the id names another one now.
    return;
  }
  if (allowed) {
    window->Close();
  }
}

int64_t WindowManager::FindByFrame(uint64_t token_hi,
                                   uint64_t token_lo) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const auto at = frame_li_.find({token_hi, token_lo});
  return at == frame_li_.end() ? 0 : at->second;
}

std::vector<Window*> WindowManager::FindByOrigin(
    const url::Origin& origin) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  std::vector<Window*> window_li;
  for (const auto& [id, window] : window_li_) {
    content::WebContents* contents = window->web_contents();
    content::RenderFrameHost* frame =
        contents ? contents->GetPrimaryMainFrame() : nullptr;
    if (frame && frame->GetLastCommittedOrigin() == origin) {
      window_li.push_back(window.get());
    }
  }
  return window_li;
}

void WindowManager::ClearGrantsOf(int64_t id) {
  GrantClearWindow(id);
  std::erase_if(frame_li_, [id](const auto& item) {
    return item.second == id;
  });
}

void WindowManager::OnMainFrameReadyToCommit(Window* window,
                                             uint64_t token_hi,
                                             uint64_t token_lo,
                                             const url::Origin& origin) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!Find(window->id())) {
    return;
  }
  // The token is a caller from here on, and its grant is there before the
  // renderer can run a script of the document. The old document may still be
  // running: its token and grant stay until it is replaced.
  PublishFrame(window, token_hi, token_lo, origin);
  pending_frame_li_.insert_or_assign(
      window->id(), PendingFrame{token_hi, token_lo, origin});
}

void WindowManager::OnMainFrameCommitted(Window* window) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!Find(window->id())) {
    return;
  }
  const auto at = pending_frame_li_.find(window->id());
  PendingFrame pending;
  if (at != pending_frame_li_.end()) {
    pending = at->second;
    pending_frame_li_.erase(at);
  } else {
    // A restore from the back/forward cache has no ready-to-commit step: the
    // frame that is there now names the document that came back.
    content::WebContents* contents = window->web_contents();
    content::RenderFrameHost* frame =
        contents ? contents->GetPrimaryMainFrame() : nullptr;
    if (!frame) {
      return;
    }
    const blink::LocalFrameToken token = frame->GetFrameToken();
    pending.token_hi = token.value().GetHighForSerialization();
    pending.token_lo = token.value().GetLowForSerialization();
    pending.origin = frame->GetLastCommittedOrigin();
  }
  // The old document is gone: every token of the window but the live one is
  // retired, and the live one is published again so no stale entry survives.
  ClearGrantsOf(window->id());
  PublishFrame(window, pending.token_hi, pending.token_lo, pending.origin);
}

void WindowManager::PublishFrame(Window* window,
                                 uint64_t token_hi,
                                 uint64_t token_lo,
                                 const url::Origin& origin) {
  frame_li_.insert_or_assign({token_hi, token_lo}, window->id());
  GrantPublish(token_hi, token_lo, window->id(), window->cap(),
               origin.opaque() ? std::string() : origin.Serialize());
}

WindowCaller WindowManager::CallerOf(const HostCaller& caller) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  WindowCaller who;
  who.is_host = caller.kind == CallerKind::kHost;
  // The startup script speaks for the application; its hint is the window it
  // means, where it names one.
  if (who.is_host) {
    who.window_id = caller.window_id;
    return who;
  }
  who.origin = OriginOf(caller);
  switch (caller.kind) {
    case CallerKind::kPage: {
      const int64_t id =
          FindByFrame(caller.token_hi, caller.token_lo);
      // The document that is in the window now is the one the context was
      // made for: a navigation that moved it is another caller.
      Window* window = FindLive(id);
      content::WebContents* contents =
          window ? window->web_contents() : nullptr;
      content::RenderFrameHost* frame =
          contents ? contents->GetPrimaryMainFrame() : nullptr;
      if (!frame || frame->GetLastCommittedOrigin() != who.origin) {
        LOG(WARNING) << "web0: " << who.origin.Serialize()
                     << " does not speak for the window " << id;
        return WindowCaller();
      }
      who.window_id = id;
      return who;
    }
    case CallerKind::kWorker: {
      // A worker has no token the host can see: its origin names the window,
      // and more than one window of that origin is no window at all.
      const std::vector<Window*> window_li = FindByOrigin(who.origin);
      if (window_li.size() != 1) {
        LOG(WARNING) << "web0: " << who.origin.Serialize() << " names "
                     << window_li.size() << " windows";
        return WindowCaller();
      }
      who.window_id = window_li.front()->id();
      return who;
    }
    case CallerKind::kHost:
      break;
  }
  return WindowCaller();
}

bool WindowManager::Allow(const WindowCaller& caller,
                          WindowAction action,
                          int64_t target) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // The startup script speaks for the application and holds every
  // capability.
  if (caller.is_host) {
    return true;
  }
  // The caller is the document that is there now: one that was in the window
  // earlier, a document of another origin, and a window on its way out, is
  // not it. `CallerOf` resolved the origin and the frame already.
  const Window* own = FindLive(caller.window_id);
  if (!own) {
    LOG(WARNING) << "web0: a call from window " << caller.window_id
                 << ", which is not there";
    return false;
  }
  // A page or a worker acts as the window it belongs to, and only where its
  // origin is one the client trusts (1602).
  if (!IsTrustedOrigin(caller.origin)) {
    LOG(WARNING) << "web0: " << caller.origin.Serialize()
                 << " is not a trusted origin";
    return false;
  }
  const std::optional<CapSet>& need = CapOf(action);
  if (!need) {
    // The vocabulary is a closed set of the build: a name it dropped is a
    // missing grant, never a zero a `HasCap` would read as everything.
    LOG(ERROR) << "web0: the capability vocabulary has no name for the "
               << ActionName(action) << " of a window";
    return false;
  }
  bool allowed = false;
  if (action == WindowAction::kCreate || target == caller.window_id) {
    allowed = HasCap(own->cap(), *need);
  } else {
    // Another window is reachable through `win:others`, and only within what
    // that window itself is granted: a window with no capability is nothing
    // to a caller that is not the host.
    const std::optional<CapSet>& others = CapOf(WindowAction::kOthers);
    const Window* other = FindLive(target);
    allowed = others && HasCap(own->cap(), *others) && other &&
              HasCap(other->cap(), *need);
  }
  if (!allowed) {
    LOG(WARNING) << "web0: " << caller.origin.Serialize() << " (window "
                 << caller.window_id << ") may not " << ActionName(action)
                 << " the window " << target << "; " << CapNameLi(*need)
                 << " is missing";
  }
  return allowed;
}

WindowState WindowManager::StateOf(int64_t id) const {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const Window* window = Find(id);
  return window ? StateOfWindow(*window) : WindowState();
}

WindowState WindowManager::StateOfWindow(const Window& window) const {
  WindowState state;
  state.bounds = window.content_bounds();
  state.show = window.state();
  state.on_top = window.is_on_top();
  state.focused = window.is_focused();
  return state;
}

void WindowManager::OnWindowClosed(Window* window) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const int64_t id = window->id();
  const uint32_t generation = window->generation();
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&WindowManager::Drop,
                                weak_factory_.GetWeakPtr(), id,
                                generation));
}

void WindowManager::OnWindowEvent(Window* window, NativeWindowEvent event) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!observer_ || Find(window->id()) != window) {
    // The window is not in the table yet, or is on its way out.
    return;
  }
  observer_->WindowEvent(
      WindowEventInfo{WindowHandle{window->id(), window->generation()},
                      KindOf(event), StateOfWindow(*window)});
}

void WindowManager::OnWindowKind(Window* window,
                                 WindowEventKind kind,
                                 const std::u16string& title) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!observer_ || Find(window->id()) != window) {
    // The window is not in the table yet, or is on its way out.
    return;
  }
  observer_->WindowEvent(
      WindowEventInfo{WindowHandle{window->id(), window->generation()}, kind,
                      StateOfWindow(*window), title});
}

void WindowManager::Drop(int64_t id, uint32_t generation) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  const auto at = window_li_.find(id);
  if (at == window_li_.end() || at->second->generation() != generation) {
    // The window was already let go, or the id names another one now.
    return;
  }
  std::unique_ptr<Window> window = std::move(at->second);
  window_li_.erase(at);
  pending_frame_li_.erase(id);
  // Every token the window ever published, including one of a navigation
  // that never committed, is no caller any more (1603).
  ClearGrantsOf(id);
  // A write still queued names a window that is gone: every waiter hears it.
  if (const auto move = move_li_.find(id); move != move_li_.end()) {
    std::vector<WindowWrite<gfx::Point>::Done> waiters =
        move->second.TakeWaiters();
    move_li_.erase(move);
    WindowWrite<gfx::Point>::Answer(std::move(waiters), false, gfx::Rect());
  }
  if (const auto bounds = bounds_li_.find(id); bounds != bounds_li_.end()) {
    std::vector<WindowWrite<gfx::Rect>::Done> waiters =
        bounds->second.TakeWaiters();
    bounds_li_.erase(bounds);
    WindowWrite<gfx::Rect>::Answer(std::move(waiters), false, gfx::Rect());
  }
  window.reset();
  const WindowHandle handle{id, generation};
  if (observer_) {
    observer_->WindowClosed(handle);
  }
  if (window_li_.empty() && observer_) {
    observer_->AllWindowsClosed();
  }
}

}  // namespace web0
