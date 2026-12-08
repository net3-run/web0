// The boundary between the client of web0 and a plugin.
//
// A plugin is a library that exports one symbol, `web0_plugin_main`. The
// host loads it, hands over its own table and gets the table of the plugin
// back. Everything a plugin calls on the host goes through `web0_pl_host_t`:
// a plugin links nothing of the host, so Windows needs no import library.
//
// Rules of the boundary:
//   * C99, basic integer types and pointers only, no C++ type.
//   * The host allocates with PartitionAlloc, the plugin with its own
//     allocator. Whoever allocates frees: a buffer a plugin hands to JS
//     carries the free function of the plugin, a pointer the host hands to a
//     plugin lives for the call alone.
//   * A plugin is trusted native code inside the process. There is no
//     sandbox between the two, a crash in a plugin is a crash of the client.
//
// C names carry the prefix `web0_pl_`. The Rust side is `web0-plugin-sys`.

#ifndef WEB0_PLUGIN_H_
#define WEB0_PLUGIN_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Version and size.
//
// Every struct that crosses the boundary starts with `abi_version` and
// `struct_size`, and only grows at its end. A side reads a field once the
// struct of the other side is long enough to hold it:
//
//   WEB0_PL_FIELD_END(web0_pl_host_t, add_obj) <= host->struct_size
//
// and refuses the other side when the major version differs. A minor version
// differs in what was appended, never in what was there.

#define WEB0_PL_ABI_VERSION 0x00010000u
#define WEB0_PL_ABI_MAJOR(version) ((uint32_t)(version) >> 16)
#define WEB0_PL_ABI_MINOR(version) ((uint32_t)(version) & 0xffffu)
// The offset behind a field: the length a struct needs to hold it.
#define WEB0_PL_FIELD_END(type, field) \
  (offsetof(type, field) + sizeof(((type*)0)->field))

typedef int32_t web0_pl_status_t;
enum {
  // The call succeeded.
  WEB0_PL_OK = 0,
  // The plugin threw. The exception hangs on the env before the return.
  WEB0_PL_THROW = 1,
  // The other side runs another ABI: another major version, or a struct too
  // short for a field this side needs.
  WEB0_PL_ERR_ABI = 2,
  // An argument of the call is malformed: a name that is empty or taken, a
  // tag no slot holds, an entry that is missing.
  WEB0_PL_ERR_ARG = 3
};

// A JS context on its own thread, owned by the host. A function that belongs
// to a context takes it first.
struct web0_pl_env;
typedef struct web0_pl_env* web0_pl_env_t;

// A future a plugin hands to the host. The async card gives it poll, wake
// and drop.
struct web0_pl_future;
typedef struct web0_pl_future web0_pl_future_t;

// A V8 local handle as one machine word. It lives for one call on the
// current thread: to keep the value, a plugin trades it for a handle.
// 0 is an empty handle, the host reads it as JS undefined.
typedef uintptr_t web0_pl_value_t;

typedef struct web0_pl_str_t {
  const char* data;
  size_t len;
} web0_pl_str_t;

typedef struct web0_pl_buf_t {
  const uint8_t* data;
  size_t len;
} web0_pl_buf_t;

typedef int32_t web0_pl_tag_t;
enum {
  // An empty slot, what a zeroed slot is.
  WEB0_PL_TAG_NONE = 0,
  WEB0_PL_TAG_BOOL = 1,
  WEB0_PL_TAG_I32 = 2,
  WEB0_PL_TAG_U32 = 3,
  WEB0_PL_TAG_I64 = 4,
  WEB0_PL_TAG_U64 = 5,
  WEB0_PL_TAG_F64 = 6,
  // A pointer, an opaque resource among them.
  WEB0_PL_TAG_PTR = 7,
  // Bytes to read.
  WEB0_PL_TAG_BUF = 8,
  // UTF-8.
  WEB0_PL_TAG_STR = 9,
  WEB0_PL_TAG_VALUE = 10,
  // A `web0_pl_future_t*`.
  WEB0_PL_TAG_FUTURE = 11
};

typedef union web0_pl_slot_u {
  int32_t b;
  int32_t i32;
  uint32_t u32;
  int64_t i64;
  uint64_t u64;
  double f64;
  void* ptr;
  web0_pl_buf_t buf;
  web0_pl_str_t str;
  web0_pl_value_t val;
  web0_pl_future_t* fut;
} web0_pl_slot_u;

// One argument or one return value. The tag says which member holds it.
typedef struct web0_pl_slot_t {
  web0_pl_tag_t tag;
  web0_pl_slot_u u;
} web0_pl_slot_t;

// The one entry of a plugin function. The host fills `argc` argument slots
// by the tags of the descriptor, the entry reads them, writes the return
// value into `ret` and returns the status. No host call sits in between.
typedef web0_pl_status_t (*web0_pl_fn_t)(web0_pl_env_t env,
                                         const web0_pl_slot_t* arg_li,
                                         uint32_t argc,
                                         web0_pl_slot_t* ret);

typedef struct web0_pl_fn_desc_t {
  uint32_t abi_version;
  uint32_t struct_size;
  // The name the page imports from the module of the plugin.
  const char* name;
  // `argc` tags, one per parameter.
  const web0_pl_tag_t* arg_tag_li;
  uint32_t argc;
  web0_pl_tag_t ret_tag;
  // The slow entry. A fast entry is appended when a signature allows one.
  web0_pl_fn_t entry;
} web0_pl_fn_desc_t;

// Frees a resource of a type. `obj` is what an owning box was turned into.
typedef void (*web0_pl_drop_t)(void* obj);

// An opaque resource type of a plugin: Rust owns the state, V8 owns the
// lifetime through a wrapper object.
typedef struct web0_pl_obj_desc_t {
  uint32_t abi_version;
  uint32_t struct_size;
  // The address of a static of the type's owner, unique in the process.
  const void* type_id;
  const char* type_name;
  // May be NULL for a type that holds nothing to free.
  web0_pl_drop_t drop;
} web0_pl_obj_desc_t;

struct web0_pl_host_t;
typedef struct web0_pl_host_t web0_pl_host_t;

typedef web0_pl_status_t (*web0_pl_add_fn_t)(
    const web0_pl_host_t* host,
    const web0_pl_fn_desc_t* desc);
typedef web0_pl_status_t (*web0_pl_add_obj_t)(
    const web0_pl_host_t* host,
    const web0_pl_obj_desc_t* desc);

// What the host offers. The groups are appended card by card: registration
// here, then the values and exceptions, the handles, the buffers, the async
// wake, the callbacks and the host services.
struct web0_pl_host_t {
  uint32_t abi_version;
  uint32_t struct_size;
  // Registration, called from `register_fn` of a plugin, once per process.
  // The host answers WEB0_PL_ERR_ARG to a descriptor it refuses.
  web0_pl_add_fn_t add_fn;
  web0_pl_add_obj_t add_obj;
};

// Hands the functions and the resource types of the plugin to the host.
typedef web0_pl_status_t (*web0_pl_register_t)(const web0_pl_host_t* host);
// A JS context came up on its own thread.
typedef web0_pl_status_t (*web0_pl_context_fn_t)(web0_pl_env_t env);
// A JS context is going away on its own thread.
typedef void (*web0_pl_release_fn_t)(web0_pl_env_t env);

// What a plugin is. The host zeroes the struct, writes into `struct_size`
// the bytes it allocated and calls `web0_plugin_main`.
typedef struct web0_pl_plugin_t {
  // The ABI the plugin was built against.
  uint32_t abi_version;
  // In: the bytes the host allocated. Out: the bytes the plugin filled.
  uint32_t struct_size;
  // UTF-8 and not empty, the name of the module `web0:<plugin_name>`.
  const char* plugin_name;
  // Once per process, after `web0_plugin_main`.
  web0_pl_register_t register_fn;
  // Both optional: NULL once the plugin leaves them out.
  web0_pl_context_fn_t context_created;
  web0_pl_release_fn_t context_destroyed;
} web0_pl_plugin_t;

// The one export of a plugin. On another major version, or on a host table
// short of a field the plugin needs, it returns WEB0_PL_ERR_ABI and leaves
// `out` alone. Else it fills `out` up to the shorter of the two lengths,
// writes the version and the length it filled, and returns WEB0_PL_OK.
int web0_plugin_main(const web0_pl_host_t* host, web0_pl_plugin_t* out);

// For the definition of `web0_plugin_main` in a plugin built from C.
#if defined(_WIN32)
#define WEB0_PL_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define WEB0_PL_EXPORT __attribute__((visibility("default")))
#else
#define WEB0_PL_EXPORT
#endif

#ifdef __cplusplus
}
#endif

#endif  // WEB0_PLUGIN_H_
