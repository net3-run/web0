#include "web0/client/host_service_ui.h"

#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notreached.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/render_frame_host.h"
#include "web0/client/window.h"
#include "web0/client/window_create.h"
#include "web0/plugin/cap.h"

namespace web0 {

namespace {

// The bits of the ABI state, from a snapshot of the manager.
HostWindowState ToHostState(const WindowState& state) {
  HostWindowState out;
  out.bounds = HostRect{state.bounds.x(), state.bounds.y(),
                        state.bounds.width(), state.bounds.height()};
  out.show = AbiOfState(state.show);
  out.on_top = state.on_top ? 1 : 0;
  out.focused = state.focused ? 1 : 0;
  return out;
}

gfx::Rect ToRect(const HostRect& rect) {
  return gfx::Rect(rect.x, rect.y, rect.width, rect.height);
}

HostResult ErrorOf(web0_pl_status_t status, std::string message = {}) {
  HostResult result;
  result.status = status;
  result.message = std::move(message);
  return result;
}

}  // namespace

HostServiceUi::HostServiceUi(WindowManager* manager, KeepAliveFn keep_alive)
    : manager_(manager), keep_alive_(std::move(keep_alive)) {}

HostServiceUi::~HostServiceUi() = default;

void HostServiceUi::Start() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // The client runs the receiver of the messages of the startup script in
  // its pages, from this thread (`__web0Msg`, 1303). The engine lets an
  // embedder of the shell class inject JavaScript into the main world only
  // after one switch of the process, and this client is such an embedder.
  content::RenderFrameHost::AllowInjectingJavaScript();
  alive_.store(true, std::memory_order_release);
  // The snapshot a plugin reads at once: the UI thread checks again.
  cap_bits_ = PlatformCapBits(manager_->capabilities());
  HostService::Get().PublishCapabilities(cap_bits_);
  HostService::Get().SetUi(this);
}

void HostServiceUi::Stop() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  alive_.store(false, std::memory_order_release);
  manager_ = nullptr;
  // The service cancels the calls that wait, and no task reaches this hub
  // from here on.
  HostService::Get().SetUi(nullptr);
}

bool HostServiceUi::OnUiThread() const {
  // The task of a call planned on the UI thread runs where it stands: the
  // service releases its lock first, so the task may take it again.
  return alive_.load(std::memory_order_acquire) &&
         content::BrowserThread::CurrentlyOn(content::BrowserThread::UI);
}

bool HostServiceUi::PostToUi(base::OnceClosure task) {
  // A hub that is closed takes nothing: the caller of the service cancels its
  // call instead of waiting for a task that never runs.
  if (!alive_.load(std::memory_order_acquire)) {
    return false;
  }
  // The task holds the hub: one that runs after the client shut down finds it
  // closed, and the window manager is the null one by then.
  return content::GetUIThreadTaskRunner({})->PostTask(
      FROM_HERE, base::BindOnce(&HostServiceUi::RunPosted,
                                base::WrapRefCounted(this), std::move(task)));
}

bool HostServiceUi::PostDelayedToUi(base::OnceClosure task,
                                    base::TimeDelta delay) {
  if (!alive_.load(std::memory_order_acquire)) {
    return false;
  }
  return content::GetUIThreadTaskRunner({})->PostDelayedTask(
      FROM_HERE, base::BindOnce(&HostServiceUi::RunPosted,
                                base::WrapRefCounted(this), std::move(task)),
      delay);
}

bool HostServiceUi::RequestClose(int64_t id, CloseDecided done) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!alive_.load(std::memory_order_acquire) || !manager_) {
    std::move(done).Run(true);
    return true;
  }
  Window* window = manager_->Find(id);
  if (!window || window->is_closing()) {
    std::move(done).Run(true);
    return true;
  }
  HostService::Get().RequestClose(id, window->generation(),
                                  ToHostState(manager_->StateOf(id)),
                                  std::move(done));
  return false;
}

void HostServiceUi::RunPosted(base::OnceClosure task) {
  if (!alive_.load(std::memory_order_acquire) || !manager_) {
    return;
  }
  std::move(task).Run();
}

WindowCaller HostServiceUi::Resolve(const HostCaller& caller) const {
  return manager_->CallerOf(caller);
}

bool HostServiceUi::CheckWindow(const HostCaller& caller, int64_t window_id) {
  if (!alive_.load(std::memory_order_acquire) || !manager_) {
    return false;
  }
  const WindowCaller who = Resolve(caller);
  if (!who.is_host && who.window_id == 0) {
    return false;
  }
  return manager_->Allow(who, WindowAction::kRead,
                         window_id != 0 ? window_id : who.window_id);
}

HostSender HostServiceUi::SenderOf(const HostCaller& caller) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  HostSender sender;
  if (!alive_.load(std::memory_order_acquire) || !manager_) {
    return sender;
  }
  const WindowCaller who = Resolve(caller);
  Window* window = who.window_id != 0 ? manager_->Find(who.window_id) : nullptr;
  if (!window) {
    return sender;
  }
  sender.window_id = who.window_id;
  sender.generation = window->generation();
  return sender;
}

void HostServiceUi::SendMessage(int64_t window_id,
                                const std::string& channel,
                                const std::vector<uint8_t>& bytes) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!manager_) {
    return;
  }
  Window* window = manager_->Find(window_id);
  if (!window || window->is_closing()) {
    LOG(WARNING) << "web0: a message of the startup script lost its window "
                 << window_id;
    return;
  }
  window->SendHostMessage(channel, bytes);
}

void HostServiceUi::KeepAliveChanged() {
  // The service calls this from the thread of the plugin context; the parts of
  // the browser hear it on the UI thread and read the count there (2003).
  if (!alive_.load(std::memory_order_acquire) || !keep_alive_) {
    return;
  }
  keep_alive_.Run();
}

HostResult HostServiceUi::Create(const WindowOp& op) const {
  if (!manager_) {
    return ErrorOf(WEB0_PL_ERR_STATE);
  }
  const WindowCaller who = Resolve(op.caller);
  CapSet caller_cap = kNoCap;
  if (who.is_host) {
    caller_cap = AllCap();
  } else {
    Window* own = manager_->Find(who.window_id);
    if (!own) {
      return ErrorOf(WEB0_PL_ERR_NO_WINDOW);
    }
    caller_cap = own->cap();
  }
  if (!manager_->Allow(who, WindowAction::kCreate, who.window_id)) {
    return ErrorOf(WEB0_PL_ERR_NOT_ALLOWED);
  }
  // The parent is the window the caller is the page of, or one it may act on:
  // a new window above another one follows it on the screen, so it asks for
  // `win:others` as any other window does (1303).
  if (op.parent != 0) {
    if (!who.is_host && op.parent != who.window_id &&
        !manager_->Allow(who, WindowAction::kOthers, who.window_id)) {
      return ErrorOf(WEB0_PL_ERR_NOT_ALLOWED);
    }
    if (!manager_->Find(op.parent)) {
      return ErrorOf(WEB0_PL_ERR_NO_WINDOW);
    }
  }
  // One ask, one check: the caller the UI thread resolved, and the one
  // mapping of the ask to the native options of the window.
  WindowOp ask = op;
  ask.caller_cap = caller_cap;
  ask.caller_is_host = who.is_host;
  std::string error;
  web0_pl_status_t status = WEB0_PL_OK;
  Window* window = CreateWindowChecked(manager_, ask, &error, &status);
  if (!window) {
    return ErrorOf(status, std::move(error));
  }
  HostResult result;
  result.window_id = window->id();
  result.generation = window->generation();
  result.cap = window->cap();
  result.state = ToHostState(manager_->StateOf(window->id()));
  return result;
}

WindowManager::WriteDone HostServiceUi::BoundsDone(
    scoped_refptr<HostServiceUi> self,
    int64_t window_id,
    uint32_t generation,
    uint32_t cap,
    Done done) {
  return base::BindOnce(
      [](scoped_refptr<HostServiceUi> self, int64_t window_id,
         uint32_t generation, uint32_t cap, Done done, bool ok,
         const gfx::Rect& /* bounds */) {
        if (!self->alive_.load(std::memory_order_acquire) || !self->manager_) {
          std::move(done).Run(ErrorOf(WEB0_PL_ERR_STATE));
          return;
        }
        if (!ok) {
          std::move(done).Run(ErrorOf(WEB0_PL_ERR_NO_WINDOW));
          return;
        }
        HostResult result;
        result.window_id = window_id;
        result.generation = generation;
        result.cap = cap;
        result.state = ToHostState(self->manager_->StateOf(window_id));
        std::move(done).Run(std::move(result));
      },
      std::move(self), window_id, generation, cap, std::move(done));
}

void HostServiceUi::RunWindowOp(const WindowOp& op, Done done) {
  if (!alive_.load(std::memory_order_acquire) || !manager_) {
    std::move(done).Run(ErrorOf(WEB0_PL_ERR_STATE));
    return;
  }
  if (op.kind == WindowOpKind::kCreate) {
    std::move(done).Run(Create(op));
    return;
  }
  const WindowCaller who = Resolve(op.caller);
  if (!who.is_host && who.window_id == 0) {
    std::move(done).Run(ErrorOf(WEB0_PL_ERR_NO_WINDOW));
    return;
  }
  const int64_t target = op.window_id != 0 ? op.window_id : who.window_id;
  // One call, the capabilities it names, all of them: the shape switches of
  // a `set` want `win:shape` next to `win:write`, and a caller that lacks
  // either has the whole call refused (1303).
  if (!manager_->Allow(who, WindowActionOf(op.kind), target) ||
      (WindowOpWantsShape(op) &&
       !manager_->Allow(who, WindowAction::kShape, target))) {
    std::move(done).Run(ErrorOf(WEB0_PL_ERR_NOT_ALLOWED));
    return;
  }
  Window* window = manager_->Find(target);
  if (!window || window->is_closing()) {
    // A window on its way out takes no call: its native window may be gone
    // before the turn of the loop that drops it.
    std::move(done).Run(ErrorOf(WEB0_PL_ERR_NO_WINDOW));
    return;
  }
  HostResult result;
  result.window_id = target;
  result.generation = window->generation();
  result.cap = window->cap();
  switch (op.kind) {
    case WindowOpKind::kClose:
      // The state is the one of the window before it goes: what the call
      // answers is that the close was taken.
      result.state = ToHostState(manager_->StateOf(target));
      manager_->Close(target);
      std::move(done).Run(std::move(result));
      return;
    case WindowOpKind::kShow:
      if (!manager_->Show(target)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      break;
    case WindowOpKind::kHide:
      if (!manager_->Hide(target)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      break;
    case WindowOpKind::kBoundsGet:
      break;
    case WindowOpKind::kDrag:
      if (!manager_->StartDrag(target)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      break;
    case WindowOpKind::kIgnoreMouse:
      if (!manager_->SetIgnoreMouse(target, op.ignore_mouse,
                                    op.forward_mouse)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      break;
    case WindowOpKind::kShapeSet: {
      const web0_pl_status_t shape =
          ShapeBitsStatus(cap_bits_, op.shape, op.shape_have, /*runtime=*/true);
      if (shape != WEB0_PL_OK) {
        std::move(done).Run(ErrorOf(shape));
        return;
      }
      if (!manager_->SetShape(target, op.shape, op.shape_have)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      break;
    }
    case WindowOpKind::kTitleGet:
      // The text rides in the message of the result, borrowed for the take
      // of the call (1303).
      result.state = ToHostState(manager_->StateOf(target));
      result.message = base::UTF16ToUTF8(window->title());
      std::move(done).Run(std::move(result));
      return;
    case WindowOpKind::kTitleSet:
      manager_->SetTitle(target, base::UTF8ToUTF16(op.title));
      break;
    case WindowOpKind::kFocus:
      if (!manager_->Focus(target)) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_NO_WINDOW));
        return;
      }
      break;
    case WindowOpKind::kMinimize:
    case WindowOpKind::kMaximize:
    case WindowOpKind::kRestore: {
      const bool ok = op.kind == WindowOpKind::kMinimize
                          ? manager_->Minimize(target)
                          : (op.kind == WindowOpKind::kMaximize
                                 ? manager_->Maximize(target)
                                 : manager_->Restore(target));
      if (!ok) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_NO_WINDOW));
        return;
      }
      break;
    }
    case WindowOpKind::kSet: {
      // One round trip: the shape and the title land at once, and the bounds
      // take their turn in the queue of the window, where the ask names
      // them. The answer carries the state the window landed with (1303,
      // 1605 gives the merges their own rules).
      if (op.shape_have != 0) {
        const web0_pl_status_t shape =
            ShapeBitsStatus(cap_bits_, op.shape, op.shape_have,
                            /*runtime=*/true);
        if (shape != WEB0_PL_OK) {
          std::move(done).Run(ErrorOf(shape));
          return;
        }
        if (!manager_->SetShape(target, op.shape, op.shape_have)) {
          std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
          return;
        }
      }
      if (op.title_have) {
        // The ask wrote the title, empty string included: it lands.
        manager_->SetTitle(target, base::UTF8ToUTF16(op.title));
      }
      if (op.bounds_have != 0) {
        // The sides the ask left out keep what the window has: a `set` of one
        // side never moves the window to the origin (1303).
        HostRect rect = ToHostState(manager_->StateOf(target)).bounds;
        if ((op.bounds_have & kEdgeX) != 0) {
          rect.x = op.bounds.x;
        }
        if ((op.bounds_have & kEdgeY) != 0) {
          rect.y = op.bounds.y;
        }
        if ((op.bounds_have & kEdgeWidth) != 0) {
          rect.width = op.bounds.width;
        }
        if ((op.bounds_have & kEdgeHeight) != 0) {
          rect.height = op.bounds.height;
        }
        manager_->SetBounds(
            target, ToRect(rect),
            BoundsDone(base::WrapRefCounted(this), target, window->generation(),
                       window->cap(), std::move(done)));
        return;
      }
      break;
    }
    case WindowOpKind::kMove:
    case WindowOpKind::kBoundsSet: {
      // The write lands on a later turn of the loop, after the last one of
      // its kind: every waiter hears where the window landed (1301, 1302).
      if (op.kind == WindowOpKind::kMove && !manager_->capabilities().move) {
        std::move(done).Run(ErrorOf(WEB0_PL_ERR_UNSUPPORTED));
        return;
      }
      WindowManager::WriteDone wait =
          BoundsDone(base::WrapRefCounted(this), target, window->generation(),
                     window->cap(), std::move(done));
      if (op.kind == WindowOpKind::kMove) {
        manager_->MoveTo(target, gfx::Point(op.bounds.x, op.bounds.y),
                         std::move(wait));
      } else {
        manager_->SetBounds(target, ToRect(op.bounds), std::move(wait));
      }
      return;
    }
    default:
      // The create answered before the caller was resolved: no other kind is
      // left.
      break;
  }
  result.state = ToHostState(manager_->StateOf(target));
  std::move(done).Run(std::move(result));
}

void HostServiceUi::OnWindowEvent(const WindowEventInfo& event) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  if (!alive_.load(std::memory_order_acquire)) {
    return;
  }
  HostService::Get().WindowEvent(
      event.window.id, event.window.generation, AbiEventOf(event.kind),
      ToHostState(event.state), base::UTF16ToUTF8(event.title));
}

void HostServiceUi::OnWindowClosed(const WindowHandle& window) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // The subscriptions hear `closed`, and go after it.
  HostService::Get().WindowClosed(window.id, window.generation);
}

}  // namespace web0
