#include "web0/client/site_loader.h"

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/data_pipe_producer.h"
#include "net/base/net_errors.h"
#include "net/http/http_byte_range.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_util.h"
#include "net/url_request/redirect_info.h"
#include "services/network/public/cpp/parsed_headers.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/self_deleting_url_loader_factory.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/gurl.h"
#include "web0/client/config.h"
#include "web0/client/site.h"

namespace web0 {

namespace {

// The line a response of `status` begins with.
std::string_view StatusLineOf(int status) {
  switch (status) {
    case 200:
      return "HTTP/1.1 200 OK\r\n";
    case 206:
      return "HTTP/1.1 206 Partial Content\r\n";
    case 301:
      return "HTTP/1.1 301 Moved Permanently\r\n";
    case 403:
      return "HTTP/1.1 403 Forbidden\r\n";
    case 404:
      return "HTTP/1.1 404 Not Found\r\n";
    case 405:
      return "HTTP/1.1 405 Method Not Allowed\r\n";
  }
  return "HTTP/1.1 500 Internal Server Error\r\n";
}

// `bytes a-b/total`: the range of a file a response brings.
std::string ContentRangeOf(const net::HttpByteRange& range, size_t total) {
  return base::StrCat({"bytes ",
                       base::NumberToString(range.first_byte_position()), "-",
                       base::NumberToString(range.last_byte_position()), "/",
                       base::NumberToString(total)});
}

// The headers of a response of `status` with a body of `type`.
std::string HeadersOf(int status, std::string_view type) {
  std::string raw(StatusLineOf(status));
  if (!type.empty()) {
    base::StrAppend(&raw, {"Content-Type: ", type, "\r\n"});
  }
  return raw;
}

// The bytes of a response, as the pipe producer reads them out of memory.
class BytesSource final : public mojo::DataPipeProducer::DataSource {
 public:
  BytesSource(scoped_refptr<base::RefCountedMemory> bytes,
              size_t offset,
              size_t len)
      : bytes_(std::move(bytes)),
        data_(static_cast<base::span<const uint8_t>>(*bytes_)),
        offset_(offset),
        len_(len) {}

  // mojo::DataPipeProducer::DataSource:
  uint64_t GetLength() const override { return len_; }
  ReadResult Read(uint64_t offset, base::span<char> buffer) override {
    ReadResult result;
    // The producer never reads past the length it was given: nothing to read
    // is the end of the source, and says so.
    if (offset >= len_) {
      return result;
    }
    const size_t copy =
        std::min(buffer.size(), len_ - static_cast<size_t>(offset));
    base::as_writable_bytes(buffer).copy_prefix_from(
        data_.subspan(offset_ + static_cast<size_t>(offset), copy));
    result.bytes_read = copy;
    return result;
  }
  bool MayInspectReadBuffer() const override { return false; }

 private:
  // The memory is the source's, and the span into it is taken here.
  const scoped_refptr<base::RefCountedMemory> bytes_;
  const base::span<const uint8_t> data_;
  const size_t offset_;
  const size_t len_;
};

// One request of the site. //content hands it a loader and a client: the site
// is read on a thread that may block, and answered from here once it has
// spoken. A redirect comes back as a call to `FollowRedirect`, which asks the
// new URL the same way.
class SiteLoader final : public network::mojom::URLLoader {
 public:
  explicit SiteLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client)
      : client_(std::move(client)) {}
  SiteLoader(const SiteLoader&) = delete;
  SiteLoader& operator=(const SiteLoader&) = delete;
  ~SiteLoader() override = default;

  // network::mojom::URLLoader:
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams headers_update_params,
      const std::optional<GURL>& new_url) override;
  void SetPriority(net::RequestPriority priority,
                   int32_t intra_priority_value) override {}

  // Reads the site for `request`, and answers it.
  void Start(const network::ResourceRequest& request);

 private:
  // What the site said of a path, read on a thread that may block.
  struct Read {
    SiteAnswer answer;
    net::HttpRequestHeaders headers;
  };

  // The answer of a scheme with no site behind it.
  static SiteAnswer NoSite();
  static Read ReadOf(std::string path, net::HttpRequestHeaders headers);
  void Reply(const GURL& url, bool head, Read read);
  void File(const GURL& url, bool head, Read& read);
  void Directory(const GURL& url);
  void Missing(const GURL& url, Read& read);
  void Method(const GURL& url);
  // Sends a response of `raw_headers` and `bytes` of `type`, the range of the
  // request cut out of them where there is one.
  void Send(const GURL& url,
            std::string raw_headers,
            std::string_view mime,
            std::string_view charset,
            scoped_refptr<base::RefCountedMemory> bytes,
            const std::optional<net::HttpByteRange>& range,
            bool head);
  // Ends the request with `error`, and nothing of the site.
  void Fail(int error);

  mojo::Remote<network::mojom::URLLoaderClient> client_;
  // The answer of the site may come after the request is gone.
  base::WeakPtrFactory<SiteLoader> weak_factory_{this};
  // The target of the redirect the site sent, kept until the client follows
  // it or the request ends.
  GURL redirect_url_;
  // The method of the request, kept for the request a redirect starts.
  std::string method_;
};

// The factory of the loaders of the site, as //content asks for one.
class SiteLoaderFactory final : public network::SelfDeletingURLLoaderFactory {
 public:
  // The key is one that only the maker of a self-deleting class can hand out:
  // nothing else makes a factory of this.
  SiteLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
      base::SelfDeletingPassKey key)
      : network::SelfDeletingURLLoaderFactory(std::move(receiver), key) {}
  SiteLoaderFactory(const SiteLoaderFactory&) = delete;
  SiteLoaderFactory& operator=(const SiteLoaderFactory&) = delete;

 private:
  ~SiteLoaderFactory() override = default;

  // network::mojom::URLLoaderFactory:
  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader,
      int32_t request_id,
      uint32_t options,
      const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& traffic_annotation)
      override;
};

// static
SiteAnswer SiteLoader::NoSite() {
  static constexpr std::string_view kWhy = "the site is not open";
  web0_site_answer_t raw = {};
  raw.kind = WEB0_SITE_MISSING;
  raw.why = web0_site_text_t{kWhy.data(), kWhy.size()};
  raw.denied = 1;
  return SiteAnswer(raw);
}

// static
SiteLoader::Read SiteLoader::ReadOf(std::string path,
                                    net::HttpRequestHeaders headers) {
  const Site* site = GetConfig().site.get();
  if (!site) {
    // The scheme answers, but nothing is behind it: no config named a site.
    return Read{NoSite(), std::move(headers)};
  }
  return Read{site->Read(path), std::move(headers)};
}

void SiteLoader::Start(const network::ResourceRequest& request) {
  // A HEAD asks what a GET would say, and gets no body.
  method_ = request.method;
  const bool head = method_ == "HEAD";
  if (!head && request.method != "GET") {
    Method(request.url);
    return;
  }
  // The path of the URL is the path of the site, percent-encoded as it came.
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&SiteLoader::ReadOf, std::string(request.url.path()),
                     request.headers),
      base::BindOnce(&SiteLoader::Reply, weak_factory_.GetWeakPtr(),
                     request.url, head));
}

void SiteLoader::FollowRedirect(
    network::HttpRequestHeadersUpdateParams /* headers_update_params */,
    const std::optional<GURL>& new_url) {
  // The site moves a directory to the path with the slash that ends it. The
  // client follows the target it was told, or names another in `new_url`: one
  // of another scheme or host ends the request, as one it never names.
  const GURL target =
      new_url && !new_url->is_empty() ? *new_url : redirect_url_;
  // Followed or refused, the target is kept no longer: the request is over,
  // or the one it starts brings its own.
  redirect_url_ = GURL();
  if (target.is_empty() || target.scheme() != kAppScheme ||
      target.host() != kAppHost) {
    Fail(net::ERR_UNSAFE_REDIRECT);
    return;
  }
  // The request is over where the client dropped it, whatever it asks next.
  if (!client_.is_bound()) {
    return;
  }
  // The target is a directory of the site: it needs nothing of the request
  // the redirect came from, not even a range. A HEAD stays one.
  network::ResourceRequest request;
  request.url = target;
  request.method = method_;
  Start(request);
}

void SiteLoader::Reply(const GURL& url, bool head, Read read) {
  switch (read.answer.kind()) {
    case WEB0_SITE_FILE:
      File(url, head, read);
      return;
    case WEB0_SITE_DIR:
      Directory(url);
      return;
    case WEB0_SITE_MISSING:
      Missing(url, read);
      return;
  }
  Fail(net::ERR_FAILED);
}

void SiteLoader::File(const GURL& url, bool head, Read& read) {
  scoped_refptr<base::RefCountedMemory> bytes = read.answer.TakeBytes();
  // The type of the file, with the encoding where the type is text.
  const std::string type =
      read.answer.charset().empty()
          ? std::string(read.answer.mime())
          : base::StrCat(
                {read.answer.mime(), "; charset=", read.answer.charset()});

  // The range the request asked for, where it asked for one. One range of a
  // file is all the site serves: a list of them, or one past the end, is not
  // there to give.
  std::optional<net::HttpByteRange> range;
  const std::optional<std::string> header =
      read.headers.GetHeader(net::HttpRequestHeaders::kRange);
  if (header) {
    std::vector<net::HttpByteRange> range_li;
    if (!net::HttpUtil::ParseRangeHeader(*header, &range_li) ||
        range_li.size() != 1 ||
        !range_li.front().ComputeBounds(bytes->size())) {
      Fail(net::ERR_REQUEST_RANGE_NOT_SATISFIABLE);
      return;
    }
    range = range_li.front();
  }

  std::string raw_headers = HeadersOf(range ? 206 : 200, type);
  base::StrAppend(&raw_headers, {"Accept-Ranges: bytes\r\n"});
  if (range) {
    base::StrAppend(
        &raw_headers,
        {"Content-Range: ", ContentRangeOf(*range, bytes->size()), "\r\n"});
  }
  Send(url, std::move(raw_headers), read.answer.mime(), read.answer.charset(),
       std::move(bytes), range, head);
}

void SiteLoader::Directory(const GURL& url) {
  // The same path with the slash that ends it: what the page wrote named a
  // directory, and the page under it resolves its own relative paths there.
  const std::string path = base::StrCat({url.path(), "/"});
  GURL::Replacements add_slash;
  add_slash.SetPathStr(std::string_view(path));
  const GURL target = url.ReplaceComponents(add_slash);
  redirect_url_ = target;

  net::RedirectInfo info;
  // The request that follows keeps its method: a HEAD stays one.
  info.new_method = method_;
  info.status_code = 301;
  info.new_url = target;

  auto head = network::mojom::URLResponseHead::New();
  head->headers = net::HttpResponseHeaders::TryToCreate(
      base::StrCat({HeadersOf(301, ""), "Location: ", target.spec(),
                    "\r\nContent-Length: 0\r\n\r\n"}));
  head->encoded_data_length = 0;
  client_->OnReceiveRedirect(info, std::move(head));
}

void SiteLoader::Missing(const GURL& url, Read& read) {
  // A path the site refuses is a fault of the page, or of the site that wrote
  // it: the log says which, and the page gets a status either way.
  if (read.answer.denied()) {
    LOG(WARNING) << "web0: the site refuses " << url.path() << ": "
                 << read.answer.why();
  } else {
    LOG(INFO) << "web0: the site has no " << url.path() << ": "
              << read.answer.why();
  }
  const std::string body = base::StrCat({read.answer.why(), "\n"});
  Send(url,
       HeadersOf(read.answer.denied() ? 403 : 404, "text/plain; charset=utf-8"),
       "text/plain", "utf-8",
       base::MakeRefCounted<base::RefCountedString>(std::move(body)),
       std::nullopt, /*head=*/false);
}

void SiteLoader::Method(const GURL& url) {
  // The site is read, not written: a HEAD is a GET without the body.
  static constexpr std::string_view kBody = "the site serves GET and HEAD\n";
  std::string raw_headers = HeadersOf(405, "text/plain; charset=utf-8");
  base::StrAppend(&raw_headers, {"Allow: GET, HEAD\r\n"});
  Send(url, std::move(raw_headers), "text/plain", "utf-8",
       base::MakeRefCounted<base::RefCountedString>(std::string(kBody)),
       std::nullopt, /*head=*/false);
}

void SiteLoader::Send(const GURL& url,
                      std::string raw_headers,
                      std::string_view mime,
                      std::string_view charset,
                      scoped_refptr<base::RefCountedMemory> bytes,
                      const std::optional<net::HttpByteRange>& range,
                      bool head) {
  // The bytes in a pipe, cut to the range where there is one. The pipe is
  // written as the client reads it: the thread that serves a page does not
  // wait for it.
  size_t offset = 0;
  size_t len = bytes->size();
  if (range) {
    offset = static_cast<size_t>(range->first_byte_position());
    len = static_cast<size_t>(range->last_byte_position()) - offset + 1;
  }
  // The length of the body is known here, for the page and for a HEAD: the
  // headers end with it.
  base::StrAppend(&raw_headers,
                  {"Content-Length: ", base::NumberToString(len), "\r\n\r\n"});
  scoped_refptr<net::HttpResponseHeaders> headers =
      net::HttpResponseHeaders::TryToCreate(raw_headers);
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
  if (head) {
    // The answer of a HEAD is its headers, and the length of the body a GET
    // would bring: the pipe is not written at all.
    producer.reset();
  } else {
    auto writer = std::make_unique<mojo::DataPipeProducer>(std::move(producer));
    writer->Write(std::make_unique<BytesSource>(bytes, offset, len),
                  base::DoNothingWithBoundArgs(std::move(writer)));
  }

  auto response = network::mojom::URLResponseHead::New();
  response->headers = std::move(headers);
  response->mime_type = std::string(mime);
  response->charset = std::string(charset);
  response->parsed_headers =
      network::PopulateParsedHeaders(response->headers.get(), url);
  const base::Time now = base::Time::Now();
  const base::TimeTicks ticks = base::TimeTicks::Now();
  response->request_time = now;
  response->request_start = ticks;
  response->response_time = now;
  response->response_start = ticks;
  response->load_timing.request_start_time = now;
  response->load_timing.request_start = ticks;
  response->content_length = static_cast<int64_t>(len);
  client_->OnReceiveResponse(std::move(response), std::move(consumer),
                             std::nullopt);

  // A HEAD brought nothing: the body it did not bring is counted as nothing.
  const size_t body = head ? 0 : len;
  network::URLLoaderCompletionStatus status(net::OK);
  status.encoded_data_length = base::ByteSize(body);
  status.encoded_body_length = base::ByteSize(body);
  status.decoded_body_length = base::ByteSize(body);
  status.completion_time = base::TimeTicks::Now();
  client_->OnComplete(status);
}

void SiteLoader::Fail(int error) {
  // The client may have dropped the request already, and nothing waits for an
  // error then.
  if (client_.is_bound()) {
    client_->OnComplete(network::URLLoaderCompletionStatus(error));
    client_.reset();
  }
}

void SiteLoaderFactory::CreateLoaderAndStart(
    mojo::PendingReceiver<network::mojom::URLLoader> loader,
    int32_t /* request_id */,
    uint32_t /* options */,
    const network::ResourceRequest& request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client,
    const net::MutableNetworkTrafficAnnotationTag& /* traffic_annotation */) {
  // One scheme, one host: a URL of anything else is not of this factory.
  if (request.url.scheme() != kAppScheme || request.url.host() != kAppHost) {
    mojo::Remote<network::mojom::URLLoaderClient> remote(std::move(client));
    remote->OnComplete(
        network::URLLoaderCompletionStatus(net::ERR_INVALID_URL));
    return;
  }
  auto site_loader = std::make_unique<SiteLoader>(std::move(client));
  site_loader->Start(request);
  // The receiver owns the loader: the request ends when the client is gone.
  mojo::MakeSelfOwnedReceiver(std::move(site_loader), std::move(loader));
}

}  // namespace

mojo::PendingRemote<network::mojom::URLLoaderFactory>
CreateSiteLoaderFactory() {
  mojo::PendingRemote<network::mojom::URLLoaderFactory> remote;
  base::MakeSelfDeleting<SiteLoaderFactory>(
      remote.InitWithNewPipeAndPassReceiver());
  return remote;
}

}  // namespace web0
