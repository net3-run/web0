#include "web0/client/site.h"

#include <stdint.h>

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/memory/ref_counted_memory.h"
#include "build/build_config.h"
#include "url/origin.h"
#include "web0/include/web0_site.h"

namespace web0 {

namespace {

// The bytes of a file as the engine allocated them: the engine frees them
// when the last reference to them goes.
class RustMemory final : public base::RefCountedMemory {
 public:
  RustMemory(uint8_t* at, size_t len) : at_(at), len_(len) {}

 private:
  ~RustMemory() override { web0_site_bytes_free(at_, len_); }

  base::span<const uint8_t> AsSpan() const override {
    // The engine gave the bytes and their length: both are right.
    return UNSAFE_BUFFERS(base::span(at_, len_));
  }

  uint8_t* const at_;
  const size_t len_;
};

// A text the engine takes, as the client holds it.
web0_site_text_t TextOf(std::string_view text) {
  return web0_site_text_t{text.data(), text.size()};
}

// The platform file a handle names: a descriptor of a POSIX system, a HANDLE
// of Windows.
base::PlatformFile PlatformFileOf(uintptr_t handle) {
#if BUILDFLAG(IS_WIN)
  return reinterpret_cast<base::PlatformFile>(handle);
#else
  return static_cast<base::PlatformFile>(handle);
#endif
}

}  // namespace

scoped_refptr<base::RefCountedMemory> SiteAnswer::TakeBytes() {
  if (raw_.at != nullptr) {
    scoped_refptr<base::RefCountedMemory> bytes =
        base::MakeRefCounted<RustMemory>(raw_.at, raw_.len);
    // The memory is the reference's now: this answer does not let it go twice.
    raw_.at = nullptr;
    return bytes;
  }
  if (raw_.handle == kNoHandle) {
    return nullptr;
  }
  base::File file(PlatformFileOf(raw_.handle));
  raw_.handle = kNoHandle;
  std::vector<uint8_t> bytes(raw_.len);
  size_t at = 0;
  while (at < bytes.size()) {
    std::optional<size_t> read =
        file.Read(static_cast<int64_t>(at), base::span(bytes).subspan(at));
    if (!read || *read == 0) {
      break;
    }
    at += *read;
  }
  bytes.resize(at);
  return base::MakeRefCounted<base::RefCountedBytes>(std::move(bytes));
}

base::File SiteAnswer::TakeFile() {
  if (raw_.handle == kNoHandle) {
    return base::File();
  }
  base::File file(PlatformFileOf(raw_.handle));
  raw_.handle = kNoHandle;
  return file;
}

// static
std::unique_ptr<Site> Site::Open(const base::FilePath& root,
                                 std::string* error) {
  // A path of any platform is UTF-8 where the client holds it.
  const std::string text = root.AsUTF8Unsafe();
  web0_site_text_t why = {nullptr, 0};
  web0_site_t* raw = web0_site_new(TextOf(text), &why);
  if (!raw) {
    if (error) {
      *error = why.len == 0 ? std::string() : std::string(why.at, why.len);
    }
    return nullptr;
  }
  return std::unique_ptr<Site>(new Site(raw));
}

Site::Site(web0_site_t* raw) : raw_(raw) {}

Site::~Site() {
  web0_site_free(raw_);
}

SiteAnswer Site::Read(std::string_view path,
                      uint64_t offset,
                      uint64_t len,
                      bool head) const {
  return SiteAnswer(web0_site_read(raw_, TextOf(path), offset, len, head));
}

// static
bool Site::IsOrigin(const url::Origin& origin) {
  // One host, and no port: the port of the scheme is none, so a site that has
  // one is another site.
  return origin.scheme() == kAppScheme && origin.host() == kAppHost &&
         origin.port() == 0;
}

}  // namespace web0
