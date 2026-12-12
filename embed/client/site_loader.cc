#include "web0/client/site_loader.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/self_deleting.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "net/base/net_errors.h"
#include "net/http/http_byte_range.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/http/http_util.h"
#include "net/url_request/redirect_info.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "url/gurl.h"
#include "web0/client/config.h"
#include "web0/client/loader_support.h"
#include "web0/client/site.h"

namespace web0 {

namespace {

// `bytes a-b/total`: the range of a file a response brings.
std::string ContentRangeOf(const net::HttpByteRange& range, size_t total) {
  return base::StrCat({"bytes ",
                       base::NumberToString(range.first_byte_position()), "-",
                       base::NumberToString(range.last_byte_position()), "/",
                       base::NumberToString(total)});
}

// One request of the site. //content hands it a loader and a client: the site
// is read on a thread that may block, and answered from here once it has
// spoken. A redirect comes back as a call to `FollowRedirect`, which asks the
// new URL the same way.
class SiteLoader final : public MemoryLoader {
 public:
  explicit SiteLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client)
      : MemoryLoader(std::move(client)) {}
  SiteLoader(const SiteLoader&) = delete;
  SiteLoader& operator=(const SiteLoader&) = delete;
  ~SiteLoader() override = default;

  // network::mojom::URLLoader:
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams headers_update_params,
      const std::optional<GURL>& new_url) override;

  // MemoryLoader:
  void Start(const network::ResourceRequest& request) override;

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
  void Method();

  // The answer of the site may come after the request is gone.
  base::WeakPtrFactory<SiteLoader> weak_factory_{this};
  // The target of the redirect the site sent, kept until the client follows
  // it or the request ends.
  GURL redirect_url_;
  // The method of the request, kept for the request a redirect starts.
  std::string method_;
};

// The factory of the loaders of the site, as //content asks for one.
class SiteLoaderFactory final : public MemoryLoaderFactory {
 public:
  // The key is one that only the maker of a self-deleting class can hand out:
  // nothing else makes a factory of this.
  SiteLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
      base::SelfDeletingPassKey key)
      : MemoryLoaderFactory(std::move(receiver), key) {}
  SiteLoaderFactory(const SiteLoaderFactory&) = delete;
  SiteLoaderFactory& operator=(const SiteLoaderFactory&) = delete;

 private:
  ~SiteLoaderFactory() override = default;

  // MemoryLoaderFactory:
  bool Accepts(const GURL& url) const override {
    // One scheme, one host: a URL of anything else is not of this factory.
    return url.scheme() == kAppScheme && url.host() == kAppHost;
  }
  std::unique_ptr<MemoryLoader> MakeLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client) override {
    return std::make_unique<SiteLoader>(std::move(client));
  }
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
    Method();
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
  if (!is_bound()) {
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

  std::string extra_headers = "Accept-Ranges: bytes\r\n";
  size_t offset = 0;
  size_t len = bytes->size();
  if (range) {
    offset = static_cast<size_t>(range->first_byte_position());
    len = static_cast<size_t>(range->last_byte_position()) - offset + 1;
    base::StrAppend(&extra_headers,
                    {"Content-Range: ", ContentRangeOf(*range, bytes->size()),
                     "\r\n"});
  }
  SendBytes(range ? 206 : 200, type, extra_headers, std::move(bytes), offset,
            len, head);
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
  head->headers = net::HttpResponseHeaders::TryToCreate(base::StrCat(
      {HeadersOf(301, "", 0), "Location: ", target.spec(), "\r\n\r\n"}));
  head->encoded_data_length = 0;
  client()->OnReceiveRedirect(info, std::move(head));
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
  SendBytes(read.answer.denied() ? 403 : 404, "text/plain; charset=utf-8",
            base::MakeRefCounted<base::RefCountedString>(std::move(body)),
            /*head=*/false);
}

void SiteLoader::Method() {
  // The site is read, not written: a HEAD is a GET without the body.
  static constexpr std::string_view kBody = "the site serves GET and HEAD\n";
  SendBytes(405, "text/plain; charset=utf-8", "Allow: GET, HEAD\r\n",
            base::MakeRefCounted<base::RefCountedString>(std::string(kBody)),
            /*head=*/false);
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
