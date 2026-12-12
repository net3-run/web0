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

 private:
  // base::Thread:
  void Init() override;
  void CleanUp() override;
  void StopOnThread(std::shared_ptr<base::WaitableEvent> done);

  Site* site_;
  GURL entry_;
  std::vector<std::string> arg_li_;
  Runtime::DoneCallback on_done_;
  bool test_;
  HostServices services_;
  bool stopped_ = false;
  std::atomic<Runtime*> runtime_{nullptr};
  std::unique_ptr<Runtime> own_runtime_;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_HOST_THREAD_H_
