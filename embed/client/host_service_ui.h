#ifndef WEB0_CLIENT_HOST_SERVICE_UI_H_
#define WEB0_CLIENT_HOST_SERVICE_UI_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "web0/client/window_mgr.h"
#include "web0/plugin/host_service.h"

namespace web0 {

// The UI side of the plugin window calls (1302): it resolves the caller from
// the token of its frame or the origin of its worker, applies the capability
// model, and runs the operation on the window manager. It posts every task
// with a reference to itself, so a task that outlives the client sees the hub
// closed and touches nothing.
class HostServiceUi final : public HostUi,
                            public base::RefCountedThreadSafe<HostServiceUi> {
 public:
  // The keep-alive of the tray, on the UI thread (2003): the service woke the
  // hub, and the parts of the browser read the count themselves.
  using KeepAliveFn = base::RepeatingCallback<void()>;

  HostServiceUi(WindowManager* manager, KeepAliveFn keep_alive);
  HostServiceUi(const HostServiceUi&) = delete;
  HostServiceUi& operator=(const HostServiceUi&) = delete;

  // HostUi:
  bool OnUiThread() const override;
  bool PostToUi(base::OnceClosure task) override;
  bool PostDelayedToUi(base::OnceClosure task, base::TimeDelta delay) override;
  void RunWindowOp(const WindowOp& op, Done done) override;
  bool CheckWindow(const HostCaller& caller, int64_t window_id) override;
  HostSender SenderOf(const HostCaller& caller) override;
  void SendMessage(int64_t window_id,
                   const std::string& channel,
                   const std::vector<uint8_t>& bytes) override;
  void KeepAliveChanged() override;

  // The hub comes up on the UI thread, before the first window: it publishes
  // the capability snapshot and becomes the UI side of the service.
  void Start();
  // The client is closing: the pending calls are cancelled and no posted task
  // runs from here on. The window manager goes after this.
  void Stop();

  // Asks the close subscribers of the window, on the UI thread. True where
  // the window closes at once; false where the answer comes through `done`
  // on the UI thread, once the subscribers ran or the ask timed out (1303).
  bool RequestClose(int64_t id, CloseDecided done);

  // What the window manager says, on the UI thread.
  void OnWindowEvent(const WindowEventInfo& event);
  void OnWindowClosed(const WindowHandle& window);

 private:
  friend class base::RefCountedThreadSafe<HostServiceUi>;
  ~HostServiceUi() override;

  // The window the caller speaks for, as the window manager resolves it.
  WindowCaller Resolve(const HostCaller& caller) const;
  // The answer of a write of the bounds, once the window landed there: the
  // state of the window, or the reason the write found none.
  static WindowManager::WriteDone BoundsDone(scoped_refptr<HostServiceUi> self,
                                             int64_t window_id,
                                             uint32_t generation,
                                             uint32_t cap,
                                             Done done);
  // The window a call makes, with the policy of 1602 applied.
  HostResult Create(const WindowOp& op) const;
  // Runs a task the service posted, where the hub is still there.
  void RunPosted(base::OnceClosure task);

  raw_ptr<WindowManager> manager_;
  std::atomic<bool> alive_{false};
  // The capabilities of the platform, as the bits of WEB0_PL_WINCAP_*: the
  // snapshot the plugins read at once, and the check of a shape.
  uint32_t cap_bits_ = 0;
  // The keep-alive of the tray, on the UI thread (2003).
  KeepAliveFn keep_alive_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_HOST_SERVICE_UI_H_
