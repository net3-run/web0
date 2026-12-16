#include "web0/client/host/host_thread.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/process/process.h"
#include "base/time/time.h"
#include "web0/client/site.h"

namespace web0::host {

HostThread::HostThread(Site* site,
                       const GURL& entry,
                       std::vector<std::string> arg_li,
                       Runtime::DoneCallback on_done,
                       bool test,
                       HostServices services)
    : base::Thread("Web0Host"),
      site_(site),
      entry_(entry),
      arg_li_(std::move(arg_li)),
      on_done_(std::move(on_done)),
      test_(test),
      services_(std::move(services)) {}

HostThread::~HostThread() {
  StopHost(0);
}

bool HostThread::StartHost() {
  if (!Start()) {
    LOG(ERROR) << "web0: the host thread did not start";
    if (on_done_) {
      std::move(on_done_).Run(false, "the host thread did not start");
    }
    return false;
  }
  return true;
}

void HostThread::StopHost(int exit_code) {
  if (stopped_) {
    return;
  }
  stopped_ = true;
  if (!IsRunning()) {
    return;
  }
  Runtime* runtime = runtime_.load();
  if (runtime) {
    // A script in a long loop is interrupted here, from this thread.
    runtime->Terminate();
  }
  // The event is reference counted: a timed-out wait may leave the task in
  // the queue, and it must not signal a destroyed stack object.
  auto done = std::make_shared<base::WaitableEvent>(
      base::WaitableEvent::ResetPolicy::AUTOMATIC,
      base::WaitableEvent::InitialState::NOT_SIGNALED);
  task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(&HostThread::StopOnThread, base::Unretained(this), done));
  if (!done->TimedWait(base::Seconds(2))) {
    // A native call the script is in is not interrupted by anything V8 can
    // do: the process ends, rather than tearing down a thread that still
    // runs V8 (1601).
    LOG(ERROR) << "web0: the host thread did not stop, exit " << exit_code;
    base::Process::TerminateCurrentProcessImmediately(exit_code);
  }
  // The runtime is gone: the thread has nothing left to run.
  base::Thread::Stop();
}

void HostThread::StopOnThread(std::shared_ptr<base::WaitableEvent> done) {
  Runtime* runtime = runtime_.load();
  if (runtime) {
    runtime->Stop();
  }
  done->Signal();
}

#if BUILDFLAG(WEB0_DEV)
void HostThread::InterruptScript() {
  Runtime* runtime = runtime_.load();
  if (runtime) {
    // A script in a long loop is interrupted here, from this thread; the
    // runtime is up until the precheck task answers (2005).
    runtime->Terminate();
  }
}

void HostThread::PrecheckHostScript(base::OnceCallback<void(bool)> done) {
  if (stopped_.load(std::memory_order_acquire)) {
    // The host is stopping: the compile will never run, and the UI side
    // hears `false` for it (2005).
    std::move(done).Run(false);
    return;
  }
  task_runner()->PostTask(FROM_HERE,
                          base::BindOnce(&HostThread::PrecheckOnThread,
                                         base::Unretained(this),
                                         std::move(done)));
}

void HostThread::PrecheckOnThread(base::OnceCallback<void(bool)> done) {
  Runtime* runtime = runtime_.load();
  // A task that landed past StopOnThread names a client that is going away:
  // the runtime is still here, `stopped_` is what says not to touch it
  // (2005). The runner of the host runs the tasks in order, so a stop that
  // was asked before this task was posted is decided already.
  if (!stopped_.load(std::memory_order_acquire) && runtime) {
    runtime->PrecheckReload(std::move(done));
    return;
  }
  std::move(done).Run(false);
}

void HostThread::ReloadHostScript(Runtime::DoneCallback on_done,
                                  base::OnceClosure on_reloaded) {
  if (stopped_.load(std::memory_order_acquire)) {
    // The host is stopping: no run follows, and the UI side hears the end of
    // the reload all the same (2005).
    std::move(on_reloaded).Run();
    return;
  }
  // No interrupt here: the run before stopped at its precheck, on the thread
  // of its isolate, and nothing of it can hold a turn (2005).
  task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(&HostThread::ReloadOnThread, base::Unretained(this),
                     std::move(on_done), std::move(on_reloaded)));
}

void HostThread::ReloadOnThread(Runtime::DoneCallback on_done,
                                base::OnceClosure on_reloaded) {
  Runtime* runtime = runtime_.load();
  if (!stopped_.load(std::memory_order_acquire) && runtime) {
    runtime->Rebuild(std::move(on_done));
  }
  if (on_reloaded) {
    // The end of the reload, whatever became of the host: the UI side reads
    // its phase, and the weak guard drops it where the client is going away
    // (2005).
    std::move(on_reloaded).Run();
  }
}
#endif

void HostThread::Init() {
  own_runtime_ = std::make_unique<Runtime>(site_, entry_, arg_li_,
                                           std::move(on_done_), test_,
                                           services_);
  runtime_.store(own_runtime_.get());
  own_runtime_->Start();
}

void HostThread::CleanUp() {
  Runtime* runtime = runtime_.load();
  if (runtime) {
    runtime->Stop();
  }
  runtime_.store(nullptr);
  own_runtime_.reset();
}

}  // namespace web0::host
