#include "web0/client/renderer/plugin_frame_observer.h"

#include <utility>

#include "base/task/sequenced_task_runner.h"
#include "content/public/renderer/render_frame.h"
#include "third_party/blink/public/platform/web_security_origin.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_frame.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "url/origin.h"
#include "web0/plugin/plugin_context.h"

namespace web0 {

PluginFrameObserver::PluginFrameObserver(content::RenderFrame* frame)
    : content::RenderFrameObserver(frame) {}

PluginFrameObserver::~PluginFrameObserver() = default;

void PluginFrameObserver::OnDestruct() {
  delete this;
}

void PluginFrameObserver::DidCreateScriptContext(v8::Local<v8::Context> context,
                                                 int32_t world_id) {
  // Only the main world of a frame gets the plugin global. An isolated world
  // is the page's own code with a different context, and a subframe's worlds
  // are its own.
  if (world_id != 0 || !render_frame()) {
    return;
  }
  // A fenced frame gets nothing, whatever its origin is granted.
  if (render_frame()->IsInFencedFrameTree()) {
    return;
  }
  // A context of the same frame may still be there: let it go first.
  context_.reset();
  blink::WebLocalFrame* frame = render_frame()->GetWebFrame();
  if (!frame) {
    return;
  }
  const blink::WebSecurityOrigin security =
      frame->GetDocument().GetSecurityOrigin();
  // A subframe gets a plugin global only when every ancestor is of its own
  // origin: a frame inside a cross-origin document is not the application,
  // even where it asks for an app-origin ancestor of its own. The top frame
  // token of such a chain names the window of the page.
  for (blink::WebFrame* parent = frame->Parent(); parent;
       parent = parent->Parent()) {
    if (!security.IsSameOriginWith(parent->GetSecurityOrigin())) {
      return;
    }
  }
  // The sequence of the frame, where a pending future of the plugin is polled
  // again (0306).
  scoped_refptr<base::SequencedTaskRunner> runner;
  if (base::SequencedTaskRunner::HasCurrentDefault()) {
    runner = base::SequencedTaskRunner::GetCurrentDefault();
  }
  // The token of the top frame names the window of the page on the UI thread
  // (1302). A same-origin subframe has a context of its own, but the window it
  // speaks for is the one of its top document, whose token the UI thread
  // registered.
  blink::WebLocalFrame* token_frame = frame;
  if (!render_frame()->IsMainFrame()) {
    blink::WebFrame* top = frame->Top();
    if (top && top->IsWebLocalFrame()) {
      token_frame = top->ToWebLocalFrame();
    }
  }
  const blink::LocalFrameToken token = token_frame->GetLocalFrameToken();
  context_ = std::make_unique<PluginContext>(
      v8::Isolate::GetCurrent(), context, url::Origin(security),
      std::move(runner), CallerKind::kPage,
      token.value().GetHighForSerialization(),
      token.value().GetLowForSerialization());
  if (!context_->Install()) {
    // Nothing the origin may import: no `__web0Bind` at all.
    context_.reset();
  }
}

void PluginFrameObserver::WillReleaseScriptContext(
    v8::Local<v8::Context> context,
    int32_t world_id) {
  if (world_id == 0 && context_ && context_->context() == context) {
    context_.reset();
  }
}

}  // namespace web0
