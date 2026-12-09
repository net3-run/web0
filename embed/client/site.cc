#include "web0/client/site.h"

#include <stdint.h>

#include <span>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/memory/ref_counted_memory.h"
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

}  // namespace

scoped_refptr<base::RefCountedMemory> SiteAnswer::TakeBytes() {
  if (raw_.at == nullptr) {
    return nullptr;
  }
  scoped_refptr<base::RefCountedMemory> bytes =
      base::MakeRefCounted<RustMemory>(raw_.at, raw_.len);
  // The memory is the reference's now: this answer does not let it go twice.
  raw_.at = nullptr;
  return bytes;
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

SiteAnswer Site::Read(std::string_view path) const {
  return SiteAnswer(web0_site_read(raw_, TextOf(path)));
}

// static
bool Site::IsOrigin(const url::Origin& origin) {
  // One host, and no port: the port of the scheme is none, so a site that has
  // one is another site.
  return origin.scheme() == kAppScheme && origin.host() == kAppHost &&
         origin.port() == 0;
}

}  // namespace web0
