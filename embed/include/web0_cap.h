// The capability vocabulary of web0, in Rust, for the client in C++.
//
// A capability is one thing a caller of the host services may do with a
// window: read it, write it, change its shape, create one, reach the windows
// of others, send a message to the startup script, keep the app alive. The
// names are a small closed set: a name that is not here is refused, never
// taken for a smaller grant (1602).
//
// Rules of the boundary:
//   * C99, basic integer types and pointers only, no C++ type.
//   * A span names where UTF-8 text starts and how many bytes it holds.
//   * The names are the strings of the JavaScript side, and the bit of a
//     capability is stable: see `web0_cap_of_name`.
//   * Nothing is allocated: the strings here live as long as the process.
//
// C names carry the prefix `web0_cap_`. The Rust side is `web0_cap`.

#ifndef WEB0_CAP_H_
#define WEB0_CAP_H_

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
} web0_cap_text_t;

// Every capability the vocabulary has, as the bits of a set.
uint32_t web0_cap_all(void);

// What an application page gets without a grant: `win:read` and
// `win:write`, so moving, minimizing and renaming its own window need no
// setup.
uint32_t web0_cap_app_page(void);

// The bit of the capability `name` names, or -1 where the vocabulary has no
// such name, including where the bytes are not UTF-8.
int32_t web0_cap_of_name(web0_cap_text_t name);

// The name of the capability whose bit is `bit`. A span that names nothing
// where `bit` is not one capability of the vocabulary.
web0_cap_text_t web0_cap_name(uint32_t bit);

// Whether every capability of `sub` is one of `super_set`: a caller hands a
// window it creates no more than it holds.
bool web0_cap_subset(uint32_t sub, uint32_t super_set);

#ifdef __cplusplus
}
#endif

#endif  // WEB0_CAP_H_
