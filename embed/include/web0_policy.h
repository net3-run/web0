// The policy engine of web0, in Rust, for the client in C++.
//
// The engine says which page may use a permission or import a module. A rule
// is an origin pattern and the names it allows. A request is allowed where a
// rule about that origin has the name, and nothing else is: no prompt, and
// nothing kept from one request to the next.
//
// Rules of the boundary:
//   * C99, basic integer types and pointers only, no C++ type.
//   * A C string ends with a null byte. A span names where text starts and
//     how many bytes it holds. Either is UTF-8. In a request, text that is
//     not UTF-8 is taken for missing; in a rule, it is a wrong rule.
//   * The engine allocates what it keeps, and frees it in
//     `web0_policy_free`. Nothing else crosses.
//   * Build the policy once, before the first window. From then on it only
//     reads, takes nothing of its own, and any thread may read.
//
// C names carry the prefix `web0_policy_`. The Rust side is `web0_policy`.

#ifndef WEB0_POLICY_H_
#define WEB0_POLICY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A span of UTF-8 text.
typedef struct {
  const char* at;
  size_t len;
} web0_policy_text_t;

// One rule as the client hands it over: the startup script makes them with
// `allow` of `web0:app` (1602).
typedef struct {
  // The origin pattern. Null is a wrong rule, as one that is not a pattern.
  const char* origin;
  // The names the rule allows: permissions, `plugin:<module>` or `*`. The
  // list ends with null. Null is a rule that allows nothing.
  const char* const* allow_li;
} web0_policy_rule_t;

// The policy of the process: the rules compiled once.
typedef struct web0_policy_t web0_policy_t;

// Where a request comes from.
typedef struct {
  // The scheme and the host, as the engine of URLs writes them.
  web0_policy_text_t scheme;
  web0_policy_text_t host;
  // 0 where the origin has no port.
  uint16_t port;
  // An opaque origin: `data:`, or a frame in a sandbox.
  bool opaque;
  // A frame in a fenced frame.
  bool fenced;
} web0_policy_site_t;

// Compiles `rule_count` rules. No rule is a policy that allows nothing. The
// result is for `web0_policy_free`. Where a rule is wrong the result is null,
// and `error` has the reason as a string, cut to what `error_len` bytes hold.
web0_policy_t* web0_policy_new(const web0_policy_rule_t* rule_li,
                               size_t rule_count,
                               char* error,
                               size_t error_len);

// Lets a policy go. Null is allowed.
void web0_policy_free(web0_policy_t* policy);

// Whether the policy lets the page at `site` have what `name` names, as the
// a rule writes it: a permission, or `plugin:<module>`. False where anything
// is missing or wrong.
bool web0_policy_allows(const web0_policy_t* policy,
                        const web0_policy_site_t* site,
                        web0_policy_text_t name);

// Whether a rule of the policy is about the page at `site`: the page may
// enter an application window. False where anything is missing or wrong.
bool web0_policy_trusted(const web0_policy_t* policy,
                         const web0_policy_site_t* site);

#ifdef __cplusplus
}
#endif

#endif  // WEB0_POLICY_H_
