#ifndef WEB0_CLIENT_SITE_H_
#define WEB0_CLIENT_SITE_H_

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "url/origin.h"
#include "web0/include/web0_site.h"

namespace base {
class RefCountedMemory;
}  // namespace base

namespace web0 {

// The site an application is: the files of a directory, as the URLs of
// `app://localhost/`. The engine in Rust (0205) maps a path to a file, checks
// that the file system keeps it inside the directory, reads it, and names its
// type; this is the shell it is held behind.
inline constexpr char kAppScheme[] = "app";
inline constexpr char kAppHost[] = "localhost";
// The site as a URL begins: what a relative path of a page resolves against.
inline constexpr char kAppUrl[] = "app://localhost/";

// One answer of the site, freed when this goes: a file of it may be some
// megabytes, and the answer may be let go of before it is filled in.
class SiteAnswer {
 public:
  // The handle of an answer whose body is not an open file.
  static constexpr uintptr_t kNoHandle = ~uintptr_t{0};

  explicit SiteAnswer(web0_site_answer_t raw) : raw_(raw) {}
  SiteAnswer(const SiteAnswer&) = delete;
  SiteAnswer& operator=(const SiteAnswer&) = delete;
  SiteAnswer(SiteAnswer&& other) noexcept : raw_(other.raw_) {
    other.raw_.at = nullptr;
    other.raw_.handle = kNoHandle;
  }
  SiteAnswer& operator=(SiteAnswer&& other) noexcept {
    if (this != &other) {
      web0_site_answer_free(&raw_);
      raw_ = other.raw_;
      other.raw_.at = nullptr;
      other.raw_.handle = kNoHandle;
    }
    return *this;
  }
  ~SiteAnswer() { web0_site_answer_free(&raw_); }

  int32_t kind() const { return raw_.kind; }
  // The type of a file, and the encoding of its text where it has one. Empty
  // for a type without one, and for an answer that is not a file.
  std::string_view mime() const { return TextOf(raw_.mime); }
  std::string_view charset() const { return TextOf(raw_.charset); }
  // The body of a file as memory: the bytes of the answer, or the open file
  // read here. Empty for an answer that is not a file.
  scoped_refptr<base::RefCountedMemory> TakeBytes();
  // The open file a long body is read from, from its start, or an invalid
  // file where the body is at `TakeBytes`. The answer lets neither go after.
  base::File TakeFile();
  // The length of the body of the answer.
  size_t len() const { return raw_.len; }
  // The length of the whole file.
  uint64_t size() const { return raw_.size; }
  // Why a path is not served, and whether the site refused it rather than
  // finding it absent.
  std::string_view why() const { return TextOf(raw_.why); }
  bool denied() const { return raw_.denied != 0; }

 private:
  static std::string_view TextOf(const web0_site_text_t& text) {
    return text.len == 0 ? std::string_view()
                         : std::string_view(text.at, text.len);
  }

  web0_site_answer_t raw_;
};

// The site of an application: what `app://localhost/` serves.
class Site {
 public:
  // The site of `root`, with the file system having resolved the directory
  // once. Nothing where it is no directory, and `error` says why.
  static std::unique_ptr<Site> Open(const base::FilePath& root,
                                    std::string* error);

  Site(const Site&) = delete;
  Site& operator=(const Site&) = delete;
  ~Site();

  // What the encoded path of a URL of the site names, for the range of the
  // file that starts at `offset` and holds `len` bytes: a `len` of zero is the
  // rest of the file. A `head` names the size and reads none of the body.
  // Reads the disk: it belongs on a thread that may block, and any thread may
  // call it.
  SiteAnswer Read(std::string_view path,
                  uint64_t offset = 0,
                  uint64_t len = 0,
                  bool head = false) const;

  // Whether `origin` is the origin of the site: the only one that is given
  // the loaders of the scheme.
  static bool IsOrigin(const url::Origin& origin);

 private:
  explicit Site(web0_site_t* raw);

  web0_site_t* raw_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_SITE_H_
