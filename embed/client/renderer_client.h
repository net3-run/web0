#ifndef WEB0_CLIENT_RENDERER_CLIENT_H_
#define WEB0_CLIENT_RENDERER_CLIENT_H_

#include "content/public/renderer/content_renderer_client.h"
#include "v8/include/v8-forward.h"

namespace content {
class RenderFrame;
}  // namespace content

namespace web0 {

// What //content asks of the embedder on the thread of the renderer: the
// lists of what a scheme may do, which Blink keeps apart from the ones of the
// browser. It has nothing else yet.
class RendererClient : public content::ContentRendererClient {
 public:
  // content::ContentRendererClient:
  void RenderThreadStarted() override;
  void RenderFrameCreated(content::RenderFrame* render_frame) override;
  void DidInitializeWorkerContextOnWorkerThread(
      v8::Local<v8::Context> context) override;
};

}  // namespace web0

#endif  // WEB0_CLIENT_RENDERER_CLIENT_H_
