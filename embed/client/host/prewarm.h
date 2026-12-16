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
// process of the app's site and tells its owner when the signal of that
// initialization came; the SiteInstance is held for the life of the process,
// so every window and the host share the one renderer.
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
  // content::RenderProcessHostObserver. The channel of the renderer may come
  // up before or after its V8: the owner hears `OnV8Initialized` (1601).
  void RenderProcessReady(content::RenderProcessHost* host) override;
  void RenderProcessHostDestroyed(content::RenderProcessHost* host) override;

  // `gin::IsolateHolder::Initialize` finished in the renderer, posted to this
  // thread: the isolate of the startup script may be made from here on (2001).
  void OnV8Initialized();
  void OnDeadline();
  // Tells the owner once, on the UI thread, after this constructor returns.
  void Notify();

  scoped_refptr<content::SiteInstance> site_;
  raw_ptr<content::RenderProcessHost> host_ = nullptr;
  ReadyCallback on_ready_;
  bool ready_ = false;
  bool failed_ = false;
  bool notified_ = false;
  base::OneShotTimer deadline_;
  base::WeakPtrFactory<Prewarm> weak_factory_{this};
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_PREWARM_H_
