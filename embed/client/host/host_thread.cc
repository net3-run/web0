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
