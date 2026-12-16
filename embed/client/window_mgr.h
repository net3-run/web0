#ifndef WEB0_CLIENT_WINDOW_MGR_H_
#define WEB0_CLIENT_WINDOW_MGR_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/browser_thread.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "url/origin.h"
#include "web0/plugin/cap.h"
#include "web0/client/window_kind.h"
#include "web0/plugin/delivery.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/window_op.h"
#include "web0/platform/native_window.h"

namespace content {
class WebContents;
}  // namespace content

namespace web0 {

class Profile;
class Window;

// What a source may do with a window is the `WindowAction` of the service
// of the plugin calls (1302), whose capability model is 1602. The identity
// comes from the host, never from the arguments of the JS.

// Who asks for a window operation.
struct WindowCaller {
  // The startup script and the plugin modules: the host itself.
  bool is_host = false;
  // The window the caller is the page of, where it is a page.
  int64_t window_id = 0;
  url::Origin origin;
};

// A window as the callers name it: the id, and the generation that tells a
// window from the one that took its id after it (ids are not reused here,
// and the generation says it all the same).
struct WindowHandle {
  int64_t id = 0;
  uint32_t generation = 1;
};

// What a window is doing, as a snapshot of the UI thread. Events carry one:
// the state of the window at the moment the event was made (1605).
struct WindowState {
  gfx::Rect bounds;
  NativeWindowState show = NativeWindowState::kNormal;
  bool on_top = false;
  bool focused = false;
};

struct WindowEventInfo {
  WindowHandle window;
  // The kinds live in window.h, where the window makes them (1302, 1303).
  WindowEventKind kind = WindowEventKind::kMoved;
  WindowState state;
  // The new text of the title bar, where the kind is one of a title (1303).
  std::u16string title;
};

// The windows of the client, all on the UI thread (1301). It creates and
// adopts them, keeps their ids and generations, coalesces the writes of the
// content origin, and is where every operation passes the identity and the
// capability check first.
class WindowManager {
 public:
  class Observer {
   public:
    // A window is gone, and has been let go. The call comes on a turn of the
    // loop after the close, never under it.
    virtual void WindowClosed(const WindowHandle& window) = 0;

    // The last window closed: the client has nothing to show (1604 adds the
    // keep-alive sources).
    virtual void AllWindowsClosed() = 0;

    // A window moved, was resized, took the focus or lost it. The event
    // comes on the UI thread, with the state of the window at that moment.
    virtual void WindowEvent(const WindowEventInfo& event) = 0;

    // The user, the system or the close box asked the window to close. True
    // where the window may close at once; false where the ask went out to
    // the subscribers of the page, and the answer comes back through
    // CloseDecided (1303).
    virtual bool WindowCloseRequested(Window* window) = 0;

   protected:
    ~Observer() = default;
  };

  WindowManager(Profile* profile, Observer* observer);
  WindowManager(const WindowManager&) = delete;
  WindowManager& operator=(const WindowManager&) = delete;
  ~WindowManager();

  // A window that loads `url`, where the empty one waits for what the
  // startup script loads. `cap` is what a caller with the window in hand may
  // do with it (1602); nothing where the platform has no more windows to
  // give.
  Window* Create(const GURL& url,
                 const NativeWindowOptions& opt,
                 WindowTrust trust,
                 CapSet cap = kNoCap,
                 NavPolicy nav = NavPolicy::kExternal);
  // A window around a WebContents another part of //content made. The shape
  // is the one the trust allows: a web window is always ordinary.
  Window* Adopt(std::unique_ptr<content::WebContents> contents,
                const NativeWindowOptions& opt,
                WindowTrust trust,
                CapSet cap = kNoCap,
                NavPolicy nav = NavPolicy::kExternal);

  Window* Find(int64_t id) const;
  // The window that shows `contents`, or nothing where //content made it
  // for something that is not one of ours.
  Window* FindByContents(content::WebContents* contents) const;
  size_t Count() const { return window_li_.size(); }
  bool empty() const { return window_li_.empty(); }

  // Closes a window, or all of them. The observer hears of each, later.
  void Close(int64_t id);
  void CloseAll();

  // One write of the content bounds that is done: the window landed there, or
  // it was gone before the write ran.
  using WriteDone = web0::WriteDone;

  // The content origin, in screen points. The writes of a turn of the loop
  // are one: the last one wins (1301), and every waiter hears the bounds the
  // window landed on. False where the platform cannot put a window where it
  // is told, or where there is no window.
  bool MoveTo(int64_t id, const gfx::Point& origin, WriteDone done = {});
  // The content area, in screen points: the same turn of the loop, and the
  // same answer to every waiter.
  bool SetBounds(int64_t id, const gfx::Rect& bounds, WriteDone done = {});
  // One move by the system, where the client cannot set the position.
  bool StartDrag(int64_t id);
  // The mouse goes to the window below. False where the platform cannot, or
  // cannot keep the moves coming.
  bool SetIgnoreMouse(int64_t id, bool ignore, bool forward);
  // Shows a window again, or takes it off the screen. False where there is no
  // window, or the platform cannot.
  bool Show(int64_t id);
  bool Hide(int64_t id);
  // Changes the runtime shape of a window: the bits of WEB0_PL_SHAPE_* the
  // caller wrote. False where the platform cannot change one of them at
  // runtime.
  bool SetShape(int64_t id, uint32_t shape, uint32_t shape_have);
  // The thin calls of 1303: one window, one native call, the events of the
  // call coming back through the window and the observer. False where there
  // is no window.
  bool Focus(int64_t id);
  bool Minimize(int64_t id);
  bool Maximize(int64_t id);
  bool Restore(int64_t id);
  bool SetTitle(int64_t id, const std::u16string& title);

  // The close box, the system or the user asked the window to close. True
  // where the window closes at once; false where the ask went out to the
  // close subscribers of the page, whose answer comes back through
  // CloseDecided (1303). The ask is refused where the window is gone or is
  // closing already.
  bool RequestClose(int64_t id);
  // The answer of the close ask `generation` of the window `id`: true
  // closes the window, false keeps it. A window that is gone, or one that
  // took the id after the ask, hears nothing.
  void CloseDecided(int64_t id, uint32_t generation, bool allowed);
  // The id of the window whose main frame is the token, 0 where none is.
  int64_t FindByFrame(uint64_t token_hi, uint64_t token_lo) const;
  // The windows whose top document committed `origin`.
  std::vector<Window*> FindByOrigin(const url::Origin& origin) const;

  // The window `caller` speaks for, as the UI thread resolves it: the frame
  // token or the origin names the window, and the document in it now is the
  // one the caller came from (1302, 1303). A caller with no window of its own
  // resolves to 0.
  WindowCaller CallerOf(const HostCaller& caller) const;

  const WindowCapabilities& capabilities() const { return capabilities_; }

  // Whether `caller` may do `action` to the window `target`. Nothing touches
  // the native window before this says yes.
  bool Allow(const WindowCaller& caller,
             WindowAction action,
             int64_t target) const;

  // The state of a window, as the UI thread has it now.
  WindowState StateOf(int64_t id) const;

  // What a Window tells the manager: it is gone, it made a WebContents for
  // another page, or its main frame committed. All come from the UI thread.
  void OnWindowClosed(Window* window);
  void OnWindowEvent(Window* window, NativeWindowEvent event);
  // The window tells of an event no native notification carried: ready, the
  // title, the page that stopped answering (1303). The title is the new text
  // where the kind is one of a title.
  void OnWindowKind(Window* window,
                    WindowEventKind kind,
                    const std::u16string& title = std::u16string());
  // The main frame of `window` is about to commit the token and the origin:
  // the window is the one a caller of that frame speaks for from now on
  // (1302), and the grant of the window is published under the token (1603).
  // The grant of the document that is still running is left alone until it
  // is replaced.
  void OnMainFrameReadyToCommit(Window* window,
                                uint64_t token_hi,
                                uint64_t token_lo,
                                const url::Origin& origin);
  // The main frame of `window` committed: the old document is gone, so every
  // other token of the window is retired and the live one is published again.
  // A restore from the back/forward cache has no ready-to-commit step, and
  // this is where its grant is made again.
  void OnMainFrameCommitted(Window* window);

 private:
  // The words of a frame token, as the table of the windows names them
  // (1302). Two words of a token make one key of the one table.
  struct FrameKey {
    uint64_t hi = 0;
    uint64_t lo = 0;

    friend bool operator==(const FrameKey&, const FrameKey&) = default;
    template <typename H>
    friend H AbslHashValue(H state, const FrameKey& key) {
      return H::combine(std::move(state), key.hi, key.lo);
    }
  };

  // The main frame of a window about to commit: the token and the origin the
  // commit will publish.
  struct PendingFrame {
    uint64_t token_hi = 0;
    uint64_t token_lo = 0;
    url::Origin origin;
  };

  // One window of the client: the window itself, and the main frame on its
  // way to commit, where one is. The two go together when the window closes.
  struct Entry {
    std::unique_ptr<Window> window;
    std::optional<PendingFrame> pending;
  };

  // The checks every new window passes, and the shape the platform can make:
  // one window where the platform has one, no capability for a web window,
  // `OrdinaryShape` and `ShapeSupported` (1301, 1602).
  bool Ready(WindowTrust trust,
             CapSet* cap,
             const NativeWindowOptions& opt,
             NativeWindowOptions* shaped) const;
  // Puts a window in the table, above `parent` where it names one. From here
  // on `name` and `loadPlugin` of `web0:app` are too late (1606).
  Window* Add(std::unique_ptr<Window> window, Window* parent);
  // The record of the window `id`, where it is in the table.
  Entry* FindEntry(int64_t id);
  const Entry* FindEntry(int64_t id) const;
  // The window `id`, where it is still open: a window on its way out takes no
  // call of the manager (1303).
  Window* FindLive(int64_t id) const;
  // The state of `window`, as the UI thread has it now.
  WindowState StateOfWindow(const Window& window) const;
  // Publishes the token and the grant of the main document of `window`: the
  // table of the callers and the grants of the process, in one place (1602,
  // 1603).
  void PublishFrame(Window* window,
                    uint64_t token_hi,
                    uint64_t token_lo,
                    const url::Origin& origin);
  // Lets a closed window go, on the turn of the loop after its close.
  void Drop(int64_t id, uint32_t generation);
  // Forgets every frame token and grant of the window, on the UI thread.
  void ClearGrantsOf(int64_t id);
  // Applies the last origin, or the last bounds, asked for in the turn that
  // posted it: one write, and every waiter hears where the window landed.
  void FlushMove(int64_t id);
  void FlushBounds(int64_t id);

  raw_ptr<Profile> profile_;
  raw_ptr<Observer> observer_;
  const WindowCapabilities capabilities_;
  int64_t next_id_ = 1;
  // The windows of the client, by id: one record each, so the close of a
  // window takes its pending frame with it.
  absl::flat_hash_map<int64_t, Entry> window_li_;
  // The frame token of the top document of a window, by the words of it.
  absl::flat_hash_map<FrameKey, int64_t> frame_li_;
  // The writes of a turn of the loop, one queue per kind: the last value of
  // the turn wins, and every waiter hears where the window landed (1301).
  WriteQueue<gfx::Point> move_li_;
  WriteQueue<gfx::Rect> bounds_li_;  // Last: the posted drops and moves are bound to it.
  base::WeakPtrFactory<WindowManager> weak_factory_{this};
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_MGR_H_
