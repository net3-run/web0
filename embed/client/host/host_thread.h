#ifndef WEB0_CLIENT_HOST_HOST_THREAD_H_
#define WEB0_CLIENT_HOST_HOST_THREAD_H_

#include <atomic>
#include <memory>
#include <string>

#include "base/synchronization/waitable_event.h"
#include "base/threading/thread.h"
#include "url/gurl.h"
#include "web0/client/host/host_services.h"
#include "web0/client/host/runtime.h"
#include "web0/web0_buildflags.h"

namespace web0 {
class Site;
}  // namespace web0

namespace web0::host {

// The thread of the startup script. The isolate, its context and every timer
// live on this thread and nowhere else; the UI thread only starts it and
// stops it. `Web0Host` is the name V8 and the profiler show (1601).
class HostThread : public base::Thread {
 public:
  HostThread(Site* site,
             const GURL& entry,
             std::vector<std::string> arg_li,
             Runtime::DoneCallback on_done,
             bool test,
             HostServices services);
  HostThread(const HostThread&) = delete;
  HostThread& operator=(const HostThread&) = delete;
  ~HostThread() override;

  // Starts the thread, and with it the entry. False where the thread did not
  // start.
  bool StartHost();

  // Interrupts the script, lets the runtime go on its thread, and stops the
  // thread, waiting at most two seconds. A script still in a native call
  // ends the process with `exit_code` (1601).
  void StopHost(int exit_code);

#if BUILDFLAG(WEB0_DEV)
  // Interrupts the script from here, without stopping anything (2005): the
  // reload of the entry is on its way, and a script in a long loop is not to
  // hold the turn the precheck lands on. Any thread may call it, as Terminate
  // is.
  void InterruptScript();
  // The compile of the entry of a reload (2005), on the thread of the
  // isolate, before anything of the run that is up goes: `done` answers on
  // the runner it was bound to, false where the entry does not compile or
  // where the host was already stopping.
  void PrecheckHostScript(base::OnceCallback<void(bool)> done);
  // Reloads the entry of the script (2005): the rebuild of the runtime on
  // the thread of the isolate. The run before went at its precheck, so
  // nothing is interrupted here. The run that follows answers `on_done`, and
  // `on_reloaded` runs on the runner it was bound to once the rebuild
  // returned, whether the entry answered already or not — and also where the
  // host was already stopping, which the weak guard on the UI thread reads
  // as the end of the reload.
  void ReloadHostScript(Runtime::DoneCallback on_done,
                        base::OnceClosure on_reloaded);
#endif

 private:
  // base::Thread:
  void Init() override;
  void CleanUp() override;
  void StopOnThread(std::shared_ptr<base::WaitableEvent> done);
#if BUILDFLAG(WEB0_DEV)
  // The compile of the entry of a reload, on the thread of the isolate
  // (2005).
  void PrecheckOnThread(base::OnceCallback<void(bool)> done);
  // The rebuild of the entry, on the thread of the isolate (2005).
  void ReloadOnThread(Runtime::DoneCallback on_done,
                      base::OnceClosure on_reloaded);
#endif

  Site* site_;
  GURL entry_;
  std::vector<std::string> arg_li_;
  Runtime::DoneCallback on_done_;
  bool test_;
  HostServices services_;
  // Set from the thread that stops the host, read on the thread of the host:
  // a task that lands after it names a client that is going away.
  std::atomic<bool> stopped_{false};
  // Non-null from Init to CleanUp: a Stop does not take the runtime away,
  // and a task that lands past StopOnThread reads `stopped_` instead (2005).
  std::atomic<Runtime*> runtime_{nullptr};
  std::unique_ptr<Runtime> own_runtime_;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_HOST_THREAD_H_
