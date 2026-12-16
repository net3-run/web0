// The mojo half of an in-memory URLLoader (0302): the response line, the
// bytes of a body, and the one completion. Both the site and the modules of
// `web0:` answer from memory, and neither has a scheme reason to spell the
// mojo types twice.

#ifndef WEB0_CLIENT_LOADER_SUPPORT_H_
#define WEB0_CLIENT_LOADER_SUPPORT_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/self_deleting.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "mojo/public/cpp/system/data_pipe_producer.h"
#include "net/base/net_errors.h"
#include "net/base/request_priority.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/self_deleting_url_loader_factory.h"
#include "services/network/public/mojom/url_loader.mojom.h"
#include "url/gurl.h"

namespace web0 {

// The line a response of `status` begins with.
std::string_view StatusLineOf(int status);

// The status line and the headers of a body of `mime` and `len`: the type,
// and the length. The caller appends its own headers, then the blank line.
std::string HeadersOf(int status, std::string_view mime, size_t len);

// The bytes of a response, as the pipe producer reads them out of memory.
class BytesSource final : public mojo::DataPipeProducer::DataSource {
 public:
  BytesSource(scoped_refptr<base::RefCountedMemory> bytes,
              size_t offset,
              size_t len);
  BytesSource(const BytesSource&) = delete;
  BytesSource& operator=(const BytesSource&) = delete;
  ~BytesSource() override;

  // mojo::DataPipeProducer::DataSource:
  uint64_t GetLength() const override;
  ReadResult Read(uint64_t offset, base::span<char> buffer) override;
  bool MayInspectReadBuffer() const override;

 private:
  // The memory is the source's, and the span into it is taken here.
  const scoped_refptr<base::RefCountedMemory> bytes_;
  const base::span<const uint8_t> data_;
  const size_t offset_;
  const size_t len_;
};

// One request answered from memory. The subclass routes the request and names
// the response; the mojo types, the bytes and the completion are here.
class MemoryLoader : public network::mojom::URLLoader {
 public:
  // Starts the answer of `request`.
  virtual void Start(const network::ResourceRequest& request) = 0;

  // network::mojom::URLLoader: a scheme of one answer has nowhere to follow a
  // redirect to.
  void FollowRedirect(
      network::HttpRequestHeadersUpdateParams headers_update_params,
      const std::optional<GURL>& new_url) override;
  void SetPriority(net::RequestPriority /* priority */,
                   int32_t /* intra_priority_value */) override {}
  ~MemoryLoader() override;

 protected:
  explicit MemoryLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client);

  // Sends a response of `status` and `mime`, and `len` bytes of `bytes` from
  // `offset` on, plus `extra_headers`; a `head` answer sends the headers and
  // the length of the body alone, behind a pipe that is empty and closed. A
  // small body is in the pipe before the call returns; a larger one is
  // written as the client reads it.
  void SendBytes(int status,
                 std::string_view mime,
                 std::string_view extra_headers,
                 scoped_refptr<base::RefCountedMemory> bytes,
                 size_t offset,
                 size_t len,
                 bool head);
  void SendBytes(int status,
                 std::string_view mime,
                 std::string_view extra_headers,
                 scoped_refptr<base::RefCountedMemory> bytes,
                 bool head) {
    const size_t size = bytes->size();
    SendBytes(status, mime, extra_headers, std::move(bytes), 0, size, head);
  }
  void SendBytes(int status,
                 std::string_view mime,
                 scoped_refptr<base::RefCountedMemory> bytes,
                 bool head) {
    SendBytes(status, mime, {}, std::move(bytes), head);
  }
  // Sends a response of `status` and `mime` whose body is `len` bytes of
  // `file` from `offset` on, plus `extra_headers`. The file is read as the
  // client reads the pipe, so a body of any length costs one open file.
  void SendFile(int status,
                std::string_view mime,
                std::string_view extra_headers,
                base::File file,
                uint64_t offset,
                uint64_t len);
  // Ends the request with `error`, and nothing of the scheme.
  void Fail(int error);
  bool is_bound() const { return client_.is_bound(); }
  mojo::Remote<network::mojom::URLLoaderClient>& client() { return client_; }

 private:
  void CompleteBytes(size_t body);

  mojo::Remote<network::mojom::URLLoaderClient> client_;
};

// The factory of a memory loader, as //content asks for one: a URL of another
// scheme is refused, and one the subclass takes gets its loader.
class MemoryLoaderFactory : public network::SelfDeletingURLLoaderFactory {
 public:
  MemoryLoaderFactory(const MemoryLoaderFactory&) = delete;
  MemoryLoaderFactory& operator=(const MemoryLoaderFactory&) = delete;

 protected:
  MemoryLoaderFactory(
      mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
      base::SelfDeletingPassKey key);
  ~MemoryLoaderFactory() override = default;

  // Whether the factory answers `url` at all.
  virtual bool Accepts(const GURL& url) const = 0;
  virtual std::unique_ptr<MemoryLoader> MakeLoader(
      mojo::PendingRemote<network::mojom::URLLoaderClient> client) = 0;

 private:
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

}  // namespace web0

#endif  // WEB0_CLIENT_LOADER_SUPPORT_H_
