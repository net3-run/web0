#include "web0/plugin/plugin_loader.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/byte_size.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/self_deleting.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/time/time.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/data_pipe_producer.h"
#include "net/base/net_errors.h"
#include "net/http/http_response_headers.h"
#include "services/network/public/cpp/parsed_headers.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/self_deleting_url_loader_factory.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/gurl.h"
#include "web0/client/cap.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

namespace {

// The words a module may not name a binding. Sorted, for the search by half.
const std::string_view kReserved[] = {
    "await",     "break",    "case",       "catch",  "class",   "const",
    "continue",  "debugger", "default",    "delete", "do",      "else",
    "enum",      "export",   "extends",    "false",  "finally", "for",
    "function",  "if",       "implements", "import", "in",      "instanceof",
    "interface", "let",      "new",        "null",   "package", "private",
    "protected", "public",   "return",     "static", "super",   "switch",
    "this",      "throw",    "true",       "try",    "typeof",  "var",
    "void",      "while",    "with",       "yield",
};

bool IsReserved(std::string_view name) {
  return std::binary_search(std::begin(kReserved), std::end(kReserved), name);
}

// The name of a function of a plugin, where it can be an export of an ES
// module.
bool IsIdentifier(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  const auto is_start = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           c == '$';
  };
  const auto is_rest = [&](char c) {
    return is_start(c) || (c >= '0' && c <= '9');
  };
  return is_start(name.front()) &&
         std::all_of(name.begin() + 1, name.end(), is_rest) &&
         !IsReserved(name) && name != "__web0_m";
}

// The module name a `web0:` URL names: `web0:example`, `web0:example/` and
// `web0://example/` all name `example`. Both loaders parse it with one rule
// (builtin.cc).
std::string ModuleOf(const GURL& url) {
  return BuiltinNameOfUrl(url.spec());
}

// The line a response of `status` begins with.
std::string_view StatusLineOf(int status) {
  switch (status) {
    case 200:
      return "HTTP/1.1 200 OK\r\n";
    case 403:
      return "HTTP/1.1 403 Forbidden\r\n";
    case 404:
      return "HTTP/1.1 404 Not Found\r\n";
    case 405:
      return "HTTP/1.1 405 Method Not Allowed\r\n";
  }
  return "HTTP/1.1 500 Internal Server Error\r\n";
}

// The headers of a response of `status` with a body of `type`.
std::string HeadersOf(int status, std::string_view type, size_t len) {
  std::string raw(StatusLineOf(status));
  base::StrAppend(&raw, {"Content-Type: ", type,
                         "\r\nAccess-Control-Allow-Origin: *"
                         "\r\nCross-Origin-Resource-Policy: cross-origin"
                         "\r\nX-Content-Type-Options: nosniff"
                         "\r\nContent-Length: ",
                         base::NumberToString(len), "\r\n\r\n"});
  return raw;
}

// The bytes of a response, as the pipe producer reads them out of memory.
class BytesSource final : public mojo::DataPipeProducer::DataSource {
 public:
  explicit BytesSource(scoped_refptr<base::RefCountedMemory> bytes)
      : bytes_(std::move(bytes)),
        data_(static_cast<base::span<const uint8_t>>(*bytes_)) {}

  uint64_t GetLength() const override { return data_.size(); }
  ReadResult Read(uint64_t offset, base::span<char> buffer) override {
    ReadResult result;
    if (offset >= data_.size()) {
      return result;
    }
    const size_t copy =
        std::min(buffer.size(), data_.size() - static_cast<size_t>(offset));
    base::as_writable_bytes(buffer).copy_prefix_from(
        data_.subspan(static_cast<size_t>(offset), copy));
    result.bytes_read = copy;
    return result;
  }
  bool MayInspectReadBuffer() const override { return false; }

 private:
  const scoped_refptr<base::RefCountedMemory> bytes_;
  const base::span<const uint8_t> data_;
};

// One request of `web0:<plugin>`.
class PluginLoader final : public network::mojom::URLLoader {
 public:
  explicit PluginLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client)
      : client_(std::move(client)) {}
  PluginLoader(const PluginLoader&) = delete;
  PluginLoader& operator=(const PluginLoader&) = delete;
  ~PluginLoader() override = default;

  // network::mojom::URLLoader:
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams /* headers_update_params */,
      const std::optional<GURL>& /* new_url */) override {
    // A module of a plugin is one answer: there is nowhere to follow it.
    Fail(net::ERR_UNSAFE_REDIRECT);
  }
  void SetPriority(net::RequestPriority /* priority */,
                   int32_t /* intra_priority_value */) override {}

  void Start(const network::ResourceRequest& request);

 private:
  void Send(int status,
            std::string_view type,
            scoped_refptr<base::RefCountedMemory> bytes,
            bool head);
  void Complete(size_t body);
  void Fail(int error);

  mojo::Remote<network::mojom::URLLoaderClient> client_;
  base::WeakPtrFactory<PluginLoader> weak_factory_{this};
};

class PluginLoaderFactory final : public network::SelfDeletingURLLoaderFactory {
 public:
  PluginLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
      base::SelfDeletingPassKey key)
      : network::SelfDeletingURLLoaderFactory(std::move(receiver), key) {}
  PluginLoaderFactory(const PluginLoaderFactory&) = delete;
  PluginLoaderFactory& operator=(const PluginLoaderFactory&) = delete;

 private:
  ~PluginLoaderFactory() override = default;

  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader,
      int32_t /* request_id */,
      uint32_t /* options */,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& /* traffic_annotation */)
      override {
    if (request.url.scheme() != kPluginScheme) {
      mojo::Remote<network::mojom::URLLoaderClient> remote(std::move(client));
      remote->OnComplete(
          network::URLLoaderCompletionStatus(net::ERR_INVALID_URL));
      return;
    }
    auto plugin_loader = std::make_unique<PluginLoader>(std::move(client));
    plugin_loader->Start(request);
    mojo::MakeSelfOwnedReceiver(std::move(plugin_loader), std::move(loader));
  }
};

void PluginLoader::Start(const network::ResourceRequest& request) {
  const bool head = request.method == "HEAD";
  if (!head && request.method != "GET") {
    Send(405, "text/plain; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>("only GET and HEAD"),
         head);
    return;
  }
  const std::string module = ModuleOf(request.url);
  if (module.empty() || !request.request_initiator) {
    Send(403, "text/plain; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>("no initiator"), head);
    return;
  }
  // A module name is a short ASCII identifier: one that is not UTF-8 names
  // nothing the client serves.
  if (!base::IsStringUTF8(module)) {
    Send(404, "text/plain; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>("no such module"), head);
    return;
  }
  // A module of the client comes before a plugin of the process (1603). It
  // is not a plugin of the policy: the rule is the trusted origin alone, and
  // the grant of the window crops the exports it brings.
  if (const BuiltinModule* builtin =
          FindBuiltin(module, BuiltinPlatformOfBuild())) {
    if (!IsTrustedOrigin(*request.request_initiator)) {
      LOG(WARNING) << "web0: the origin "
                   << request.request_initiator->Serialize()
                   << " may not import the module " << module;
      Send(403, "text/plain; charset=utf-8",
           base::MakeRefCounted<base::RefCountedString>("not allowed"), head);
      return;
    }
    // The source names every export of a page or a worker: a module request
    // carries no window, and a page may load before the UI thread published
    // the grant of its frame. The renderer crops the values with the token of
    // the frame, so a name out of the grant stays undefined (1603).
    std::string source =
        BuiltinSource(*builtin, kCallerPage | kCallerWorker, AllCap(),
                      BuiltinPlatformOfBuild());
    if (source.empty()) {
      Send(404, "text/plain; charset=utf-8",
           base::MakeRefCounted<base::RefCountedString>("no such module"), head);
      return;
    }
    Send(200, "text/javascript; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>(std::move(source)), head);
    return;
  }
  if (!IsModuleAllowed(*request.request_initiator, module)) {
    LOG(WARNING) << "web0: the policy denies plugin " << module << " to "
                 << request.request_initiator->Serialize();
    Send(403, "text/plain; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>("not allowed"), head);
    return;
  }
  const Plugin* plugin = PluginHost::Get().Find(module);
  if (!plugin) {
    Send(404, "text/plain; charset=utf-8",
         base::MakeRefCounted<base::RefCountedString>("no such plugin"), head);
    return;
  }
  // The module is the few lines the page imports. `__web0Bind` is installed
  // by the renderer side of this context; the names of the functions are
  // checked here so the source is always a module.
  const std::string name = plugin->name;
  std::string source = "const __web0_m = __web0Bind(\"" + name + "\");\n";
  for (const PluginFunction& fn : plugin->fn_li) {
    if (!IsIdentifier(fn.name)) {
      LOG(WARNING) << "web0: the plugin " << module << " has a function that "
                   << "is not an identifier: " << fn.name;
      continue;
    }
    base::StrAppend(&source,
                    {"export const ", fn.name, " = __web0_m.", fn.name, ";\n"});
  }
  source += "export {};\n";
  Send(200, "text/javascript; charset=utf-8",
       base::MakeRefCounted<base::RefCountedString>(std::move(source)), head);
}

void PluginLoader::Send(int status,
                        std::string_view type,
                        scoped_refptr<base::RefCountedMemory> bytes,
                        bool head) {
  const size_t len = bytes->size();
  scoped_refptr<net::HttpResponseHeaders> headers =
      net::HttpResponseHeaders::TryToCreate(HeadersOf(status, type, len));
  if (!headers) {
    Fail(net::ERR_FAILED);
    return;
  }
  mojo::ScopedDataPipeProducerHandle producer;
  mojo::ScopedDataPipeConsumerHandle consumer;
  if (mojo::CreateDataPipe(/*capacity_num_bytes=*/0u, producer, consumer) !=
      MOJO_RESULT_OK) {
    Fail(net::ERR_INSUFFICIENT_RESOURCES);
    return;
  }
  auto response = network::mojom::URLResponseHead::New();
  response->headers = std::move(headers);
  // The type of the body is the one of its headers, without the parameters: a
  // refusal of the loader is text, a module is JavaScript.
  response->mime_type = std::string(type.substr(0, type.find(';')));
  response->charset = "utf-8";
  response->parsed_headers =
      network::PopulateParsedHeaders(response->headers.get(), GURL());
  response->content_length = static_cast<int64_t>(len);
  client_->OnReceiveResponse(std::move(response), std::move(consumer),
                             std::nullopt);

  if (head) {
    // The answer of a HEAD is its headers, and the length of the body a GET
    // would bring: the pipe is not written at all.
    producer.reset();
    Complete(0);
    return;
  }
  auto writer = std::make_unique<mojo::DataPipeProducer>(std::move(producer));
  writer->Write(
      std::make_unique<BytesSource>(std::move(bytes)),
      base::BindOnce(
          [](std::unique_ptr<mojo::DataPipeProducer> /* writer */,
             base::WeakPtr<PluginLoader> self, size_t body, MojoResult result) {
            if (!self) {
              return;
            }
            if (result != MOJO_RESULT_OK) {
              self->Fail(net::ERR_FAILED);
              return;
            }
            self->Complete(body);
          },
          std::move(writer), weak_factory_.GetWeakPtr(), len));
}

// The completion of a response goes after its body: the client reads the
// length as the body arrives, not before it.
void PluginLoader::Complete(size_t body) {
  if (!client_.is_bound()) {
    return;
  }
  network::URLLoaderCompletionStatus completion(net::OK);
  completion.encoded_data_length = base::ByteSize(body);
  completion.encoded_body_length = base::ByteSize(body);
  completion.decoded_body_length = base::ByteSize(body);
  completion.completion_time = base::TimeTicks::Now();
  client_->OnComplete(completion);
  client_.reset();
}

void PluginLoader::Fail(int error) {
  if (client_.is_bound()) {
    client_->OnComplete(network::URLLoaderCompletionStatus(error));
    client_.reset();
  }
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
