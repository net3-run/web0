#include "web0/client/loader_support.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include "base/byte_size.h"
#include "base/files/file.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "mojo/public/cpp/bindings/self_owned_receiver.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/file_data_source.h"
#include "net/http/http_response_headers.h"
#include "services/network/public/cpp/parsed_headers.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace web0 {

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

std::string HeadersOf(int status, std::string_view mime, size_t len) {
  std::string raw(StatusLineOf(status));
  if (!mime.empty()) {
    base::StrAppend(&raw, {"Content-Type: ", mime, "\r\n"});
  }
  base::StrAppend(
      &raw, {"Content-Length: ", base::NumberToString(len), "\r\n"});
  return raw;
}

namespace {

// A body of at most this many bytes goes into the pipe in one write before the
// answer returns: the pipe takes it whole, and no producer outlives the call.
constexpr uint32_t kSmallBodyMax = 64 * 1024;

// The response whose headers are `headers`, with `len` the body a GET brings.
network::mojom::URLResponseHeadPtr ResponseOf(
    scoped_refptr<net::HttpResponseHeaders> headers,
    std::string_view mime,
    size_t len) {
  auto response = network::mojom::URLResponseHead::New();
  response->headers = std::move(headers);
  const size_t semi = mime.find(';');
  response->mime_type = std::string(mime.substr(0, semi));
  const size_t charset = mime.find("charset=");
  if (charset != std::string_view::npos) {
    response->charset = std::string(mime.substr(charset + 8));
  }
  response->parsed_headers =
      network::PopulateParsedHeaders(response->headers.get(), GURL());
  const base::Time now = base::Time::Now();
  const base::TimeTicks ticks = base::TimeTicks::Now();
  response->request_time = now;
  response->request_start = ticks;
  response->response_time = now;
  response->response_start = ticks;
  response->load_timing.request_start_time = now;
  response->load_timing.request_start = ticks;
  response->content_length = static_cast<int64_t>(len);
  return response;
}

}  // namespace

BytesSource::BytesSource(scoped_refptr<base::RefCountedMemory> bytes,
                         size_t offset,
                         size_t len)
    : bytes_(std::move(bytes)),
      data_(static_cast<base::span<const uint8_t>>(*bytes_)),
      offset_(offset),
      len_(len) {}

BytesSource::~BytesSource() = default;

uint64_t BytesSource::GetLength() const {
  return len_;
}

BytesSource::ReadResult BytesSource::Read(uint64_t offset,
                                          base::span<char> buffer) {
  ReadResult result;
  // The producer never reads past the length it was given: nothing to read is
  // the end of the source, and says so.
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

bool BytesSource::MayInspectReadBuffer() const {
  return false;
}

MemoryLoader::MemoryLoader(
    mojo::PendingRemote<network::mojom::URLLoaderClient> client)
    : client_(std::move(client)) {}

MemoryLoader::~MemoryLoader() = default;

void MemoryLoader::FollowRedirect(
    network::HttpRequestHeadersUpdateParams /* headers_update_params */,
    const std::optional<GURL>& /* new_url */) {
  Fail(net::ERR_UNSAFE_REDIRECT);
}

void MemoryLoader::SendBytes(int status,
                             std::string_view mime,
                             std::string_view extra_headers,
                             scoped_refptr<base::RefCountedMemory> bytes,
                             size_t offset,
                             size_t len,
                             bool head) {
  std::string raw_headers = HeadersOf(status, mime, len);
  raw_headers.append(extra_headers);
  raw_headers.append("\r\n");
  scoped_refptr<net::HttpResponseHeaders> headers =
      net::HttpResponseHeaders::TryToCreate(raw_headers);
  if (!headers) {
    Fail(net::ERR_FAILED);
    return;
  }
  // The body of a HEAD is nothing, and one of at most kSmallBodyMax bytes fits
  // the pipe whole: neither needs a producer, and what there is is in the pipe
  // before the answer returns. A larger body is written as the client reads
  // it.
  const size_t body = head ? 0 : len;
  const bool small = body <= kSmallBodyMax;
  mojo::ScopedDataPipeProducerHandle producer;
  mojo::ScopedDataPipeConsumerHandle consumer;
  if (mojo::CreateDataPipe(small ? static_cast<uint32_t>(body) : 0u, producer,
                           consumer) != MOJO_RESULT_OK) {
    Fail(net::ERR_INSUFFICIENT_RESOURCES);
    return;
  }
  network::mojom::URLResponseHeadPtr response =
      ResponseOf(std::move(headers), mime, len);
  if (small) {
    // The client gets the consumer first, then the body is in the pipe
    // behind it, and the pipe is closed before this call returns. The client
    // reads the end of the pipe as the end of the body: a HEAD, whose pipe is
    // empty, has one to read like any other answer.
    client_->OnReceiveResponse(std::move(response), std::move(consumer),
                               std::nullopt);
    if (!head) {
      producer->WriteAllData(
          static_cast<base::span<const uint8_t>>(*bytes).subspan(offset, len));
    }
    producer.reset();
    CompleteBytes(body);
    return;
  }
  // The pipe is written as the client reads it: the thread that serves a page
  // does not wait for it.
  auto writer = std::make_unique<mojo::DataPipeProducer>(std::move(producer));
  writer->Write(std::make_unique<BytesSource>(std::move(bytes), offset, len),
                base::DoNothingWithBoundArgs(std::move(writer)));
  client_->OnReceiveResponse(std::move(response), std::move(consumer),
                             std::nullopt);
  CompleteBytes(len);
}

void MemoryLoader::SendFile(int status,
                            std::string_view mime,
                            std::string_view extra_headers,
                            base::File file,
                            uint64_t offset,
                            uint64_t len) {
  std::string raw_headers = HeadersOf(status, mime, len);
  raw_headers.append(extra_headers);
  raw_headers.append("\r\n");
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
  auto source = std::make_unique<mojo::FileDataSource>(std::move(file));
  source->SetRange(offset, offset + len);
  auto writer = std::make_unique<mojo::DataPipeProducer>(std::move(producer));
  writer->Write(std::move(source),
                base::DoNothingWithBoundArgs(std::move(writer)));

  client_->OnReceiveResponse(ResponseOf(std::move(headers), mime, len),
                             std::move(consumer), std::nullopt);
  CompleteBytes(len);
}

void MemoryLoader::CompleteBytes(size_t body) {
  if (!client_.is_bound()) {
    return;
  }
  network::URLLoaderCompletionStatus status(net::OK);
  status.encoded_data_length = base::ByteSize(body);
  status.encoded_body_length = base::ByteSize(body);
  status.decoded_body_length = base::ByteSize(body);
  status.completion_time = base::TimeTicks::Now();
  client_->OnComplete(status);
  client_.reset();
}

void MemoryLoader::Fail(int error) {
  // The client may have dropped the request already, and nothing waits for an
  // error then.
  if (client_.is_bound()) {
    client_->OnComplete(network::URLLoaderCompletionStatus(error));
    client_.reset();
  }
}

MemoryLoaderFactory::MemoryLoaderFactory(
    mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
    base::SelfDeletingPassKey key)
    : network::SelfDeletingURLLoaderFactory(std::move(receiver), key) {}

void MemoryLoaderFactory::CreateLoaderAndStart(
    mojo::PendingReceiver<network::mojom::URLLoader> loader,
    int32_t /* request_id */,
    uint32_t /* options */,
    const network::ResourceRequest& request,
    mojo::PendingRemote<network::mojom::URLLoaderClient> client,
    const net::MutableNetworkTrafficAnnotationTag& /* traffic_annotation */) {
  if (!Accepts(request.url)) {
    mojo::Remote<network::mojom::URLLoaderClient> remote(std::move(client));
    remote->OnComplete(
        network::URLLoaderCompletionStatus(net::ERR_INVALID_URL));
    return;
  }
  std::unique_ptr<MemoryLoader> memory_loader = MakeLoader(std::move(client));
  memory_loader->Start(request);
  // The receiver owns the loader: the request ends when the client is gone.
  mojo::MakeSelfOwnedReceiver(std::move(memory_loader), std::move(loader));
}

}  // namespace web0
