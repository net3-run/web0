#ifndef WEB0_CLIENT_HOST_PREWARM_H_
#define WEB0_CLIENT_HOST_PREWARM_H_

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "content/public/browser/render_process_host_observer.h"

namespace content {
class BrowserContext;
class RenderProcessHost;
class SiteInstance;
}  // namespace content

namespace web0::host {

// The renderer of the single process, started before the first window. V8 is
// initialized by Blink on the in-process renderer thread, and the startup
// script cannot have an isolate before that (1601). The client starts a
// process of the app's site and tells its owner when it is ready; the
// SiteInstance is held for the life of the process, so every window and the
// host share the one renderer.
class Prewarm : public content::RenderProcessHostObserver {
 public:
  using ReadyCallback = base::OnceCallback<void()>;

  Prewarm(content::BrowserContext* context, ReadyCallback on_ready);
  Prewarm(const Prewarm&) = delete;
  Prewarm& operator=(const Prewarm&) = delete;
  ~Prewarm() override;

  bool ready() const { return ready_; }
  // The renderer did not start: no callback is coming.
  bool failed() const { return failed_; }

 private:
  // content::RenderProcessHostObserver:
  void RenderProcessReady(content::RenderProcessHost* host) override;
  void RenderProcessHostDestroyed(content::RenderProcessHost* host) override;

  // The renderer's channel is ready; V8 may not be initialized yet. The
  // startup script waits for the one-way guard Blink sets, polling until it
  // is true (1601).
  void WaitForV8();
  void OnDeadline();
  // Tells the owner once, on the UI thread, after this constructor returns.
  void Notify();

  scoped_refptr<content::SiteInstance> site_;
  raw_ptr<content::RenderProcessHost> host_ = nullptr;
  ReadyCallback on_ready_;
  bool ready_ = false;
  bool failed_ = false;
  bool waiting_for_v8_ = false;
  int v8_wait_count_ = 0;
  bool notified_ = false;
  base::OneShotTimer deadline_;
  base::WeakPtrFactory<Prewarm> weak_factory_{this};
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_PREWARM_H_
