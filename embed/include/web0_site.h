#ifndef WEB0_INCLUDE_WEB0_SITE_H_
#define WEB0_INCLUDE_WEB0_SITE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The C interface of the site engine, web0_site (0205): the pages of an
// application in a directory, served as one site. The engine maps the path of
// a URL to a file of the directory, checks that the file system keeps it
// there, reads it, and names its type. It does no I/O a network does, and it
// knows nothing of //content.
//
// Every text crosses this interface as a span: where it starts and how many
// bytes it holds. The engine answers with spans it keeps for the life of the
// process, but for the bytes of a file: those are the caller's, and
// `web0_site_answer_free` lets them go.
//
// A wrong pointer is a crash: the engine trusts nothing of the caller's
// memory beyond what these types say.

#ifdef __cplusplus
extern "C" {
#endif

// A span of UTF-8 text.
typedef struct {
  const char* at;
  size_t len;
} web0_site_text_t;

// The site of the process, for the client to hold.
typedef struct web0_site_t web0_site_t;

// The kinds of `web0_site_answer_t::kind`.
enum {
  // A file: `mime`, `charset` where the type has one, and `at`/`len`.
  WEB0_SITE_FILE = 0,
  // A directory asked for without the slash that ends it: the answer is a
  // redirect to the same path with the slash.
  WEB0_SITE_DIR = 1,
  // Nothing to give, and `why` says what.
  WEB0_SITE_MISSING = 2,
};

// What the path of a URL of the site comes to.
typedef struct {
  int32_t kind;
  // The type of a file, and the encoding of its text where it has one.
  web0_site_text_t mime;
  web0_site_text_t charset;
  // The body of a file: `len` bytes at `at`, unless `handle` is an open file
  // that holds them. The caller lets either go with `web0_site_answer_free`.
  uint8_t* at;
  size_t len;
  // The length of the whole file.
  uint64_t size;
  // An open file the body is read from, from its start, or `UINTPTR_MAX`
  // where `at` holds it. The caller takes it over for
  // `web0_site_answer_free` not to close it.
  uintptr_t handle;
  // Why a path is not served. `denied` tells a path the site refused from one
  // that is not there: the first is a fault of the page or of the site, the
  // second is business as usual.
  web0_site_text_t why;
  int32_t denied;
} web0_site_answer_t;

// Opens the site of `root`, a directory in UTF-8. Null where it is no site,
// and `error` is the reason, a text the engine keeps.
web0_site_t* web0_site_new(web0_site_text_t root, web0_site_text_t* error);

// Closes a site. Null is allowed.
void web0_site_free(web0_site_t* site);

// What `path` names, `path` being the encoded path of a URL of the site, for
// the range of the file that starts at `offset` and holds `len` bytes: a `len`
// of zero is the rest of the file. A `head` answers with the size and reads
// none of the body. The call may read a file: it belongs on a thread that may
// block. A site that is not open serves nothing.
web0_site_answer_t web0_site_read(const web0_site_t* site,
                                  web0_site_text_t path,
                                  uint64_t offset,
                                  uint64_t len,
                                  bool head);

// Lets the body of an answer go where it has any: the bytes, or the open
// file. Null is allowed, and so is an answer of nothing: the call is the same
// for every kind.
void web0_site_answer_free(web0_site_answer_t* answer);

// Lets bytes of the engine go: what `web0_site_answer_t::at` points at, for
// the caller that took them over. Null is allowed. The length is the one the
// answer gave.
void web0_site_bytes_free(uint8_t* at, size_t len);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // WEB0_INCLUDE_WEB0_SITE_H_
