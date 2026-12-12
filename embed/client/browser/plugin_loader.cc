#include "web0/client/browser/plugin_loader.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/logging.h"
#include "base/memory/ref_counted_memory.h"
#include "base/strings/strcat.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "url/gurl.h"
#include "web0/client/loader_support.h"
#include "web0/client/plugin_platform.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/web0_url.h"

namespace web0 {

namespace {

// A module is read by a page of another scheme, and its bytes are what it
// says: the headers of a response of `web0:` are the ones of a script of a
// data URL.
constexpr std::string_view kModuleHeaders =
    "Access-Control-Allow-Origin: *\r\n"
    "Cross-Origin-Resource-Policy: cross-origin\r\n"
    "X-Content-Type-Options: nosniff\r\n";

// One request of `web0:<plugin>`.
class PluginLoader final : public MemoryLoader {
 public:
  explicit PluginLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client)
      : MemoryLoader(std::move(client)) {}
  PluginLoader(const PluginLoader&) = delete;
  PluginLoader& operator=(const PluginLoader&) = delete;
  ~PluginLoader() override = default;

  // MemoryLoader:
  void Start(const network::ResourceRequest& request) override;

 private:
  void Refuse(int status, std::string_view text, bool head);
};

class PluginLoaderFactory final : public MemoryLoaderFactory {
 public:
  PluginLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
      base::SelfDeletingPassKey key)
      : MemoryLoaderFactory(std::move(receiver), key) {}
  PluginLoaderFactory(const PluginLoaderFactory&) = delete;
  PluginLoaderFactory& operator=(const PluginLoaderFactory&) = delete;

 private:
  ~PluginLoaderFactory() override = default;

  // MemoryLoaderFactory:
  bool Accepts(const GURL& url) const override {
    return url.scheme() == kPluginScheme;
  }
  std::unique_ptr<MemoryLoader> MakeLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client) override {
    return std::make_unique<PluginLoader>(std::move(client));
  }
};

void PluginLoader::Refuse(int status, std::string_view text, bool head) {
  SendBytes(status, "text/plain; charset=utf-8",
            base::MakeRefCounted<base::RefCountedString>(std::string(text)),
            head);
}

void PluginLoader::Start(const network::ResourceRequest& request) {
  const bool head = request.method == "HEAD";
  if (!head && request.method != "GET") {
    Refuse(405, "only GET and HEAD", head);
    return;
  }
  const std::string module = ModuleOfUrl(request.url.spec());
  if (!request.request_initiator) {
    Refuse(403, "no initiator", head);
    return;
  }
  if (module.empty()) {
    Refuse(404, "no such module", head);
    return;
  }
  // A module of the client comes before a plugin of the process (1603). It
  // is not a plugin of the policy: the rule is the trusted origin alone, and
  // the grant of the window crops the exports it brings.
  if (const BuiltinModule* builtin =
          FindBuiltin(module, BuiltinPlatformOfBuild())) {
    if (!Platform().IsTrustedOrigin(request.request_initiator->Serialize())) {
      LOG(WARNING) << "web0: the origin "
                   << request.request_initiator->Serialize()
                   << " may not import the module " << module;
      Refuse(403, "not allowed", head);
      return;
    }
    // The source names every export of a page or a worker: a module request
    // carries no window, and a page may load before the UI thread published
    // the grant of its frame. The renderer crops the values with the token of
    // the frame, so a name out of the grant stays undefined (1603).
    std::string source =
        BuiltinSource(*builtin, kCallerPage | kCallerWorker, Platform().AllCap(),
                      BuiltinPlatformOfBuild());
    if (source.empty()) {
      Refuse(404, "no such module", head);
      return;
    }
    SendBytes(200, "text/javascript; charset=utf-8", kModuleHeaders,
              base::MakeRefCounted<base::RefCountedString>(std::move(source)),
              head);
    return;
  }
  if (!Platform().IsModuleAllowed(request.request_initiator->Serialize(),
                                  module)) {
    LOG(WARNING) << "web0: the policy denies plugin " << module << " to "
                 << request.request_initiator->Serialize();
    Refuse(403, "not allowed", head);
    return;
  }
  const Plugin* plugin = PluginHost::Get().Find(module);
  if (!plugin) {
    Refuse(404, "no such plugin", head);
    return;
  }
  // The module is the few lines the page imports. `__web0Bind` is installed
  // by the renderer side of this context; the names of the functions are
  // checked here so the source is always a module.
  const std::string name = plugin->name;
  std::string source = "const __web0_m = __web0Bind(\"" + name + "\");\n";
  for (const PluginFunction& fn : plugin->fn_li) {
    if (!IsFunctionExport(fn.name)) {
      LOG(WARNING) << "web0: the plugin " << module << " has a function that "
                   << "is not an identifier: " << fn.name;
      continue;
    }
    base::StrAppend(&source,
                    {"export const ", fn.name, " = __web0_m.", fn.name, ";\n"});
  }
  source += "export {};\n";
  SendBytes(200, "text/javascript; charset=utf-8", kModuleHeaders,
            base::MakeRefCounted<base::RefCountedString>(std::move(source)),
            head);
}

}  // namespace

mojo::PendingRemote<network::mojom::URLLoaderFactory>
CreatePluginLoaderFactory() {
  mojo::PendingRemote<network::mojom::URLLoaderFactory> remote;
  base::MakeSelfDeleting<PluginLoaderFactory>(
      remote.InitWithNewPipeAndPassReceiver());
  return remote;
}

}  // namespace web0
