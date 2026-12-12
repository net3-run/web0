#include "web0/client/host/prewarm.h"

#include <optional>
#include <utility>

#include "base/logging.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "content/browser/site_instance_impl.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/process_allocation_context.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/site_instance.h"
#include "gin/public/isolate_holder.h"
#include "url/gurl.h"
#include "web0/client/site.h"

namespace web0::host {

namespace {

// The most the client waits for the renderer of the host to come up.
constexpr base::TimeDelta kReadyTimeout = base::Seconds(10);
// The pause between two looks for V8 in the renderer, and how many looks
// there are.
constexpr base::TimeDelta kWaitStep = base::Milliseconds(5);
constexpr int kWaitCount = 1000;

}  // namespace

Prewarm::Prewarm(content::BrowserContext* context, ReadyCallback on_ready)
    : on_ready_(std::move(on_ready)) {
  // A renderer that never comes, or never initializes V8, must not leave a
  // windowless client running forever.
  deadline_.Start(
      FROM_HERE, kReadyTimeout,
      base::BindOnce(&Prewarm::OnDeadline, weak_factory_.GetWeakPtr()));
  // A URL of the site is all the process needs: the site itself is opened by
  // the config, and the host reads its files on its own thread.
  site_ = content::SiteInstance::CreateForURL(context, GURL(kAppUrl));
  if (!site_) {
    LOG(ERROR) << "web0: no site instance for the host";
    failed_ = true;
    Notify();
    return;
  }
  // The process of the site, made before a window exists. The allocation
  // source says an embedder asked, not a navigation.
  auto* instance = static_cast<content::SiteInstanceImpl*>(site_.get());
  host_ = instance->GetOrCreateProcess(content::ProcessAllocationContext{
      content::ProcessAllocationSource::kEmbedder, std::nullopt});
  if (!host_) {
    LOG(ERROR) << "web0: no render process host for the host";
    failed_ = true;
    Notify();
    return;
  }
  host_->AddObserver(this);
  if (!host_->Init()) {
    LOG(ERROR) << "web0: the render process of the host did not start";
    host_->RemoveObserver(this);
    host_ = nullptr;
    failed_ = true;
    Notify();
    return;
  }
  if (host_->IsReady()) {
    RenderProcessReady(host_);
  }
}

Prewarm::~Prewarm() {
  deadline_.Stop();
  if (host_) {
    host_->RemoveObserver(this);
  }
}

void Prewarm::RenderProcessReady(content::RenderProcessHost* host) {
  if (ready_ || waiting_for_v8_) {
    return;
  }
  waiting_for_v8_ = true;
  LOG(INFO) << "web0: the render process of the host is ready";
  WaitForV8();
}

void Prewarm::WaitForV8() {
  if (!host_) {
    return;
  }
  if (!gin::IsolateHolder::Initialized()) {
    // V8 is initialized by the renderer thread within its first moments; a
    // wait longer than this means it is not coming, and the owner has to
    // know rather than keep a scriptless client alive.
    if (++v8_wait_count_ > kWaitCount) {
      failed_ = true;
      deadline_.Stop();
      LOG(ERROR) << "web0: V8 did not initialize in the renderer";
      Notify();
      return;
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, base::BindOnce(&Prewarm::WaitForV8, weak_factory_.GetWeakPtr()),
        kWaitStep);
    return;
  }
  if (ready_) {
    return;
  }
  ready_ = true;
  deadline_.Stop();
  LOG(INFO) << "web0: V8 of the renderer is initialized";
  Notify();
}

void Prewarm::OnDeadline() {
  if (ready_ || failed_) {
    return;
  }
  failed_ = true;
  LOG(ERROR) << "web0: the renderer of the host did not come up";
  Notify();
}

void Prewarm::Notify() {
  deadline_.Stop();
  if (notified_) {
    return;
  }
  notified_ = true;
  if (!on_ready_) {
    return;
  }
  // The owner is still constructing the object that holds this Prewarm: the
  // callback may not run under the constructor.
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(on_ready_)));
}

void Prewarm::RenderProcessHostDestroyed(content::RenderProcessHost* host) {
  if (host_ == host) {
    host_->RemoveObserver(this);
    host_ = nullptr;
  }
  LOG(INFO) << "web0: the render process of the host is gone";
  if (!ready_ && !failed_) {
    // The renderer went before V8 was there: the owner hears it as a ready
    // that is not `ready()`.
    failed_ = true;
    deadline_.Stop();
    Notify();
  }
}

}  // namespace web0::host
