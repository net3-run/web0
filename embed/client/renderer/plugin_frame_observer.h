#ifndef WEB0_CLIENT_RENDERER_PLUGIN_FRAME_OBSERVER_H_
#define WEB0_CLIENT_RENDERER_PLUGIN_FRAME_OBSERVER_H_

#include <memory>

#include "content/public/renderer/render_frame_observer.h"
#include "v8/include/v8-forward.h"

namespace web0 {

class PluginContext;

// The plugin side of one frame: a context is made when its main world comes
// up, and let go when it does (0302). The observer deletes itself with the
// frame.
//
// Only the main world of a trusted top document, or of a subframe whose whole
// ancestor chain is of its own origin, gets a context. A fenced frame, an
// isolated world and a cross-origin document get none: there is no
// `__web0Bind` there, and the builtin modules fail to import. The context of
// a same-origin subframe carries the token of its top frame, which is the
// window the UI thread published the grant under (1603).
class PluginFrameObserver : public content::RenderFrameObserver {
 public:
  explicit PluginFrameObserver(content::RenderFrame* frame);
  PluginFrameObserver(const PluginFrameObserver&) = delete;
  PluginFrameObserver& operator=(const PluginFrameObserver&) = delete;
  ~PluginFrameObserver() override;

 private:
  // content::RenderFrameObserver:
  void OnDestruct() override;
  void DidCreateScriptContext(v8::Local<v8::Context> context,
                              int32_t world_id) override;
  void WillReleaseScriptContext(v8::Local<v8::Context> context,
                                int32_t world_id) override;

  std::unique_ptr<PluginContext> context_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_RENDERER_PLUGIN_FRAME_OBSERVER_H_
