#include "web0/client/renderer_client.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "third_party/blink/public/platform/web_string.h"
#include "third_party/blink/public/web/web_security_policy.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/client/site.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_frame_observer.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

namespace {

v8::Local<v8::String> StringOf(v8::Isolate* isolate, const char* text) {
  return v8::String::NewFromUtf8(isolate, text, v8::NewStringType::kNormal)
      .ToLocalChecked();
}

}  // namespace

void RendererClient::RenderThreadStarted() {
  // Blink keeps lists of its own of what a scheme may do, and //content locks
  // them right after this call. A page of the site fetches, registers service
  // workers, and sends itself as a referrer, as a page of a site does.
  const blink::WebString scheme = blink::WebString::FromLatin1(kAppScheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsSupportingFetchAPI(scheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsAllowingServiceWorkers(scheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsAllowedForReferrer(scheme);

  // `web0:` modules are fetched by the module loader of Blink. The scheme is
  // there whether a plugin is loaded or not; the browser side says what it
  // holds (0302).
  const blink::WebString plugin = blink::WebString::FromLatin1(kPluginScheme);
  blink::WebSecurityPolicy::RegisterURLSchemeAsSupportingFetchAPI(plugin);
}

void RendererClient::RenderFrameCreated(content::RenderFrame* render_frame) {
  // The observer deletes itself with the frame.
  new PluginFrameObserver(render_frame);
}

void RendererClient::DidInitializeWorkerContextOnWorkerThread(
    v8::Local<v8::Context> context) {
  // A worker has no RenderFrameObserver. Its origin is on the location of the
  // worker before any script of it runs.
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope handle_scope(isolate);
  v8::Local<v8::Value> location_value;
  if (!context->Global()
           ->Get(context, StringOf(isolate, "location"))
           .ToLocal(&location_value) ||
      !location_value->IsObject()) {
    return;
  }
  v8::Local<v8::Value> origin_value;
  if (!location_value.As<v8::Object>()
           ->Get(context, StringOf(isolate, "origin"))
           .ToLocal(&origin_value) ||
      !origin_value->IsString()) {
    return;
  }
  v8::String::Utf8Value origin_text(isolate, origin_value);
  if (!*origin_text) {
    return;
  }
  scoped_refptr<base::SequencedTaskRunner> runner;
  if (base::SequencedTaskRunner::HasCurrentDefault()) {
    runner = base::SequencedTaskRunner::GetCurrentDefault();
  }
  // A worker has only its origin: the UI thread resolves the window from
  // that, and refuses where more than one could be it (1302).
  auto* plugin_context = new PluginContext(
      isolate, context, url::Origin::Create(GURL(*origin_text)),
      std::move(runner), CallerKind::kWorker, 0, 0);
  if (plugin_context->Install()) {
    // A worker has no RenderFrameObserver: the global of its context keeps
    // the plugin side, and lets it go when the worker does.
    plugin_context->Watch();
  } else {
    delete plugin_context;
  }
}

}  // namespace web0
