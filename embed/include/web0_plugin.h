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

// 0x00010009 appends the fast call of 0307: the tail of a function descriptor
// and the last entry of the host table.
#define WEB0_PL_ABI_VERSION 0x00010009u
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
  WEB0_PL_ERR_ARG = 3,
  // The value the call names is closed already: a resource that `own_take`
  // took, or a handle the plugin dropped.
  WEB0_PL_ERR_CLOSED = 4,
  // The resource is borrowed by the call under way, so an exclusive borrow
  // would alias it.
  WEB0_PL_ERR_BORROW = 5,
  // The future of the call is not ready: the host polls it again once the
  // waker of the poll fires (0306). `ret` is untouched.
  WEB0_PL_PENDING = 6,
  // The caller may not do this to the window: the capability model said no.
  WEB0_PL_ERR_NOT_ALLOWED = 7,
  // The caller has no window: the window of its frame is gone, a worker is
  // of no window of its own, or more than one window could be it.
  WEB0_PL_ERR_NO_WINDOW = 8,
  // The platform cannot do it, or not at runtime.
  WEB0_PL_ERR_UNSUPPORTED = 9,
  // The value is not in a state the call takes: a window that is closing, a
  // client that is shutting down.
  WEB0_PL_ERR_STATE = 10
};

// The JS class of an exception a plugin throws. A custom one carries the name
// of its class; the host makes the error wear it as `name`.
typedef int32_t web0_pl_err_kind_t;
enum {
  WEB0_PL_ERR_KIND_ERROR = 0,
  WEB0_PL_ERR_KIND_TYPE = 1,
  WEB0_PL_ERR_KIND_RANGE = 2,
  WEB0_PL_ERR_KIND_CUSTOM = 3
};

// A JS context on its own thread, owned by the host. A function that belongs
// to a context takes it first.
struct web0_pl_env;
typedef struct web0_pl_env* web0_pl_env_t;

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

// A future a plugin hands to the host (0306), defined under the slots it
// carries.
struct web0_pl_future_t;
typedef struct web0_pl_future_t web0_pl_future_t;

typedef int32_t web0_pl_tag_t;
enum {  // An empty slot, what a zeroed slot is.
  WEB0_PL_TAG_NONE = 0,
  WEB0_PL_TAG_BOOL = 1,
  WEB0_PL_TAG_I32 = 2,
  WEB0_PL_TAG_U32 = 3,
  // A JS number where the integer fits the safe range of a double (±2^53), a
  // BigInt past it. The host reads both on the way in and answers the same way
  // out, so a value of the range comes back as the number it was.
  WEB0_PL_TAG_I64 = 4,
  WEB0_PL_TAG_U64 = 5,
  WEB0_PL_TAG_F64 = 6,
  // A pointer, an opaque resource among them.
  WEB0_PL_TAG_PTR = 7,
  // Bytes to read: the host keeps the backing store of the buffer or the view
  // until the call ends. A shared buffer is refused: another thread may change
  // its bytes under the borrow.
  WEB0_PL_TAG_BUF = 8,
  // UTF-8.
  WEB0_PL_TAG_STR = 9,
  WEB0_PL_TAG_VALUE = 10,
  // A `web0_pl_future_t*`.
  WEB0_PL_TAG_FUTURE = 11,
  // A wrapper object of a resource of the plugin (0304). The slot holds the
  // word of the value; the host refuses at the boundary an object that is not
  // a wrapper, and `borrow` and `own_take` name the slot behind it.
  WEB0_PL_TAG_RES = 12,
  // Bytes to write in place for the call (0305). The host refuses a buffer that
  // is shared, detached, immutable or resizable by JS, an exclusive borrow of a
  // store another borrow of the call already holds, and one of a store a pin
  // holds.
  WEB0_PL_TAG_BUF_MUT = 13,
  // A JS function the page handed to the plugin (0308). The slot holds the word
  // of the value; `value_call` calls it, and `channel_new` keeps it across
  // threads.
  WEB0_PL_TAG_FN = 14
};

// The greatest number of arguments of one call, and of one descriptor of a
// function or a method: a larger count is a pointer past the descriptor, not a
// signature.
#define WEB0_PL_MAX_ARGS 32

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

// Frees a resource of a type. `obj` is what an owning box was turned into.
typedef void (*web0_pl_drop_t)(void* obj);

// The futures (0306).
//
// An `async fn` of a plugin answers JS with a Promise. The host polls the
// future as soon as the entry returns, and again on the thread of the context
// each time the waker of a pending poll fires. The waker may fire on any
// thread, which is how work of a thread pool comes back; a waker of a future
// that settled, or of a context that closed, is a no-op.

// The waker of a pending poll. `ctx` is an id of the process, not a pointer.
typedef struct web0_pl_waker_t {
  uint64_t ctx;
  void (*wake)(uint64_t ctx);
} web0_pl_waker_t;

// One poll of a future: WEB0_PL_OK with the value in `ret`, WEB0_PL_PENDING
// with `ret` untouched, or WEB0_PL_THROW with the exception on the env. The
// host calls it on the thread of the env, inside its own HandleScope and
// Context::Scope, and converts the word of `ret` after the call returns: the
// plugin opens no HandleScope of its own.
typedef web0_pl_status_t (*web0_pl_future_poll_t)(web0_pl_env_t env,
                                                  void* data,
                                                  web0_pl_waker_t waker,
                                                  web0_pl_slot_t* ret);

// A future a plugin hands to the host. `data` is the whole allocation of the
// plugin. `drop(data)` frees it exactly once, on the thread of the env, once
// the future settled or the context closed; it calls nothing of V8 and nothing
// of the host. `poll` never frees the allocation.
struct web0_pl_future_t {
  uint32_t abi_version;
  uint32_t struct_size;
  void* data;
  web0_pl_future_poll_t poll;
  web0_pl_drop_t drop;
};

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
  // `argc` names, one per parameter and in the order of the tags: UTF-8 C
  // strings, used in the message of a TypeError. NULL where the plugin names
  // none.
  const char* const* arg_name_li;
  // The fast entry of 0307, where the signature allows one, else NULL. The
  // truth of its signature is in the tags: the receiver of the call first,
  // then one argument per tag of `arg_tag_li` (a pointer to a one byte string
  // where the tag is WEB0_PL_TAG_STR), and the options of the fast call last.
  // A side reads it once the struct is long enough to hold it:
  //
  //   WEB0_PL_FIELD_END(web0_pl_fn_desc_t, fast_entry) <= desc->struct_size
  void* fast_entry;
} web0_pl_fn_desc_t;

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

// The handles of the plugin (0304).
//
// A resource crosses as a wrapper object: the host makes an object of one
// internal field, which names a slot of the table of the context, and JS keeps
// it alive as any other value. V8 drops the value once the object is gone, so
// the plugin writes no `unsafe impl Send` and keeps no list of what it handed
// over. A `web0_pl_handle_t` names a value of JS the plugin keeps across
// calls: an id of the table of the context with the generation of the entry,
// so one of a slot that was reused is closed, not another value. 0 is no
// handle.

typedef uint64_t web0_pl_handle_t;

// The greatest number of bytes a resource may report as external memory: a
// value past it is a bug of the plugin, and the host refuses the value with
// WEB0_PL_ERR_ARG. One tebibyte.
#define WEB0_PL_MAX_EXTERNAL_BYTES (((size_t)1) << 40)

// One call of a closure, as the function the host makes of it: the same shape
// as an entry, with the `data` of the descriptor in place of the env of the
// plugin.
typedef web0_pl_status_t (*web0_pl_closure_call_t)(web0_pl_env_t env,
                                                   void* data,
                                                   const web0_pl_slot_t* arg_li,
                                                   uint32_t argc,
                                                   web0_pl_slot_t* ret);

// A closure of the plugin as a JS function. `data` is what the plugin keeps of
// it; `drop` lets `data` go once JS has no function left, or when the context
// goes away. Neither runs on another thread than the one of the context, and
// `drop` runs at a point where the plugin may not call the host.
typedef struct web0_pl_closure_desc_t {
  uint32_t abi_version;
  uint32_t struct_size;
  void* data;
  web0_pl_closure_call_t call;
  // May be NULL for a closure that holds nothing to free.
  web0_pl_drop_t drop;
} web0_pl_closure_desc_t;

// Work of the plugin on a thread of the pool of the host (0306). `run(data)`
// runs with no env, no V8 and no call of the host; `drop(data)` runs after it,
// or once in place of it where the pool never ran the work, and frees the
// allocation of the plugin.
typedef void (*web0_pl_blocking_run_t)(void* data);

typedef struct web0_pl_blocking_desc_t {
  uint32_t abi_version;
  uint32_t struct_size;
  void* data;
  web0_pl_blocking_run_t run;
  web0_pl_drop_t drop;
} web0_pl_blocking_desc_t;

// The callbacks of the page (0308).
//
// A plugin calls a function of the page on the thread of its context with
// `value_call`, and takes one across threads through a channel: the host keeps
// the function as a global of the context, and runs the work of the plugin on
// the sequence of that context.

// Calls `fn` with `recv` as `this` and the `argc` arguments of `arg_li`, all
// slots of the call. A null `recv` is undefined, and the answer crosses as
// `ret_tag` into `ret`: undefined and null leave it empty. An exception stays
// on the env, the call answers WEB0_PL_THROW, and `thrown_message`, where it is
// not NULL, receives the text of it, borrowed for the call.
typedef web0_pl_status_t (*web0_pl_value_call_t)(
    web0_pl_env_t env,
    const web0_pl_slot_t* fn,
    const web0_pl_slot_t* recv,
    const web0_pl_slot_t* arg_li,
    uint32_t argc,
    web0_pl_tag_t ret_tag,
    web0_pl_slot_t* ret,
    web0_pl_str_t* thrown_message);

// One call of a channel on the thread of the context: `fn` is the word of the
// function the channel keeps, and `data` is the allocation of the plugin.
typedef web0_pl_status_t (*web0_pl_channel_run_t)(web0_pl_env_t env,
                                                  web0_pl_value_t fn,
                                                  void* data);

// The work of one channel call. `data` is the whole allocation of the plugin.
// `run` runs on the sequence of the context, and `drop(data)` frees the
// allocation exactly once after it, or in place of it where the call was
// cancelled or its context closed. Neither runs on another thread than the one
// of the context.
typedef struct web0_pl_channel_desc_t {
  uint32_t abi_version;
  uint32_t struct_size;
  void* data;
  web0_pl_channel_run_t run;
  web0_pl_drop_t drop;
} web0_pl_channel_desc_t;

// Keeps the JS function `fn` (a WEB0_PL_TAG_FN slot) for the context and names
// it with `id`, never 0. A call of the channel travels from any thread to the
// sequence of the context; the last `channel_drop` lets the function go.
typedef web0_pl_status_t (*web0_pl_channel_new_t)(web0_pl_env_t env,
                                                  const web0_pl_slot_t* fn,
                                                  uint64_t* out_id);
// Posts one call of the channel `id` and takes `desc` on WEB0_PL_OK: the host
// runs `run(env, fn, data)` on the sequence of the context, drops the
// descriptor once, and wakes `waker` where it is not zero. A closed channel is
// WEB0_PL_ERR_CLOSED; a context without a sequence of its own, WEB0_PL_ERR_STATE.
typedef web0_pl_status_t (*web0_pl_channel_call_t)(
    uint64_t id,
    const web0_pl_channel_desc_t* desc,
    web0_pl_waker_t waker);
// Posts one call of the channel `id` that wakes nothing: the call runs, and
// nothing waits for it. The host takes `desc` on WEB0_PL_OK.
typedef web0_pl_status_t (*web0_pl_channel_emit_t)(
    uint64_t id,
    const web0_pl_channel_desc_t* desc);
// Lets the channel `id` go: the calls that did not run are cancelled, each
// with one drop, and the function goes with the channel. An id the process does
// not hold is a no-op.
typedef void (*web0_pl_channel_drop_t)(uint64_t id);

// The fast call (0307). A fast entry runs without the host in between, so it
// reads the env of its context through this one call: the host maps the
// isolate the options of the call name to the env of the context that lives
// there. Where the context is gone or none is current, the host throws the
// exception on the isolate and answers NULL: the fast entry has no env to
// throw from, and V8 propagates the exception the entry left. The reads touch
// no handle and no heap of V8, which the fast call forbids. The table of this
// ABI carries the entry: a host that binds a fast template is one of this
// version.
typedef web0_pl_env_t (*web0_pl_fast_env_of_t)(void* isolate);

struct web0_pl_host_t;
typedef struct web0_pl_host_t web0_pl_host_t;

typedef web0_pl_status_t (*web0_pl_add_fn_t)(
    const web0_pl_host_t* host,
    const web0_pl_fn_desc_t* desc);
typedef web0_pl_status_t (*web0_pl_add_obj_t)(
    const web0_pl_host_t* host,
    const web0_pl_obj_desc_t* desc);
// The methods of a resource type (0308). The descriptor of a method is the one
// of a function whose first argument is the receiver: arg 0 is WEB0_PL_TAG_RES
// and `argc` is 1 plus the declared arguments. The host makes the wrapper
// objects of `type_id` carry the methods on their prototype.
typedef web0_pl_status_t (*web0_pl_add_method_t)(
    const web0_pl_host_t* host,
    const void* type_id,
    const web0_pl_fn_desc_t* desc);

// The values and the exceptions (0303). A key is a property name the host
// keeps once for the process: the same UTF-8 text answers the same id, and
// `obj_get` and `obj_set` take an id in place of the name. The other calls
// take an env and work on the thread of its context.

// Interns `key`: 0 where the host cannot intern it, as for no key.
typedef uint32_t (*web0_pl_key_intern_t)(web0_pl_env_t env,
                                         const char* key, size_t len);
// An empty JS object.
typedef web0_pl_value_t (*web0_pl_obj_new_t)(web0_pl_env_t env);
// Reads the own property `key` of `obj` as `tag` into `out`: a name of the
// prototype is no property of the plugin. `out->tag` is WEB0_PL_TAG_NONE where
// the property is absent, null or undefined. An `obj` that is not an object
// throws a TypeError on the env, with the expected and the actual type, and
// answers WEB0_PL_THROW; a `key` that is not a key answers WEB0_PL_ERR_ARG.
typedef web0_pl_status_t (*web0_pl_obj_get_t)(web0_pl_env_t env,
                                              web0_pl_value_t obj,
                                              uint32_t key,
                                              web0_pl_tag_t tag,
                                              web0_pl_slot_t* out);
// Creates the own data property `key` of `obj` from `value`: no setter of the
// prototype runs, and a key as `__proto__` stays a field. A write the object
// refuses answers WEB0_PL_ERR_ARG; an `obj` that is not an object throws a
// TypeError and answers WEB0_PL_THROW.
typedef web0_pl_status_t (*web0_pl_obj_set_t)(web0_pl_env_t env,
                                              web0_pl_value_t obj,
                                              uint32_t key,
                                              const web0_pl_slot_t* value);

// A JS array of `len` empty elements.
typedef web0_pl_value_t (*web0_pl_arr_new_t)(web0_pl_env_t env, uint32_t len);
// Reads the own element `at` of `arr` as `tag` into `out`, with the same NONE
// of `obj_get` past the end, on a hole, on null and on undefined. An `arr`
// that is not an array throws a TypeError and answers WEB0_PL_THROW.
typedef web0_pl_status_t (*web0_pl_arr_get_t)(web0_pl_env_t env,
                                              web0_pl_value_t arr,
                                              uint32_t at,
                                              web0_pl_tag_t tag,
                                              web0_pl_slot_t* out);
// Creates the own data element `at` of `arr` from `value`. A write the array
// refuses answers WEB0_PL_ERR_ARG; an `arr` that is not an array throws a
// TypeError and answers WEB0_PL_THROW.
typedef web0_pl_status_t (*web0_pl_arr_set_t)(web0_pl_env_t env,
                                              web0_pl_value_t arr,
                                              uint32_t at,
                                              const web0_pl_slot_t* value);

// Throws on the env: `kind` picks the class, an error of a custom kind wears
// `class_name` as its name, `message` is the text, and a code with `has_code`
// set rides along as the `code` property. The entry returns WEB0_PL_THROW
// next.
typedef void (*web0_pl_throw_t)(web0_pl_env_t env,
                                web0_pl_err_kind_t kind,
                                const char* message, size_t message_len,
                                const char* class_name, size_t class_name_len,
                                int32_t code, int32_t has_code);

// The handles (0304). The groups of the table are appended card by card; this
// one needs an env and works on the thread of its context, and every borrow a
// call takes is given back when the call ends.

// The host takes `box` of the type `type_id` and makes the wrapper object of
// it, reporting `external_size` bytes outside the heap of V8 to it. `out` is
// the slot of the value (WEB0_PL_TAG_VALUE). On WEB0_PL_OK the host owns the
// box and drops it with the `drop` of the type, once JS is done with the
// object or the context goes away; on any other status the plugin keeps it.
typedef web0_pl_status_t (*web0_pl_own_new_t)(web0_pl_env_t env,
                                              const void* type_id,
                                              void* box,
                                              size_t external_size,
                                              web0_pl_slot_t* out);
// The box of the wrapper `value` of `type_id` goes back to the plugin, which
// drops it: the bytes of the value leave the accounting of V8 and the wrapper
// is closed. A second take of the same wrapper answers WEB0_PL_ERR_CLOSED.
typedef web0_pl_status_t (*web0_pl_own_take_t)(web0_pl_env_t env,
                                               web0_pl_value_t value,
                                               const void* type_id,
                                               void** out);
// The plugin reads `*out` as the box of the wrapper `value` of `type_id` until
// the call ends. `exclusive` is 1 for a `&mut T`: a borrow that conflicts with
// one the call took answers WEB0_PL_ERR_BORROW, so a plugin that takes a
// resource twice refuses instead of aliasing it. Every borrow is given back
// when the entry returns, the one of a call that throws too.
typedef web0_pl_status_t (*web0_pl_borrow_t)(web0_pl_env_t env,
                                             web0_pl_value_t value,
                                             const void* type_id,
                                             int32_t exclusive,
                                             void** out);
// Writes `value` into the private slot `key` of `obj`: a `v8::Private` that JS
// cannot enumerate, read or write. A plugin handle stores there the JS
// callbacks of its resource, so the cycle of the handle and the callbacks
// stays in the heap of V8 and the collector takes it whole.
typedef web0_pl_status_t (*web0_pl_attach_t)(web0_pl_env_t env,
                                             web0_pl_value_t obj,
                                             uint32_t key,
                                             const web0_pl_slot_t* value);
// Reads the private slot `key` of `obj` into `out`, WEB0_PL_TAG_NONE where
// there is none.
typedef web0_pl_status_t (*web0_pl_attached_t)(web0_pl_env_t env,
                                               web0_pl_value_t obj,
                                               uint32_t key,
                                               web0_pl_slot_t* out);
// A strong handle of `value`, which keeps it across calls; 0 where the host
// cannot keep it.
typedef web0_pl_handle_t (*web0_pl_keep_t)(web0_pl_env_t env,
                                           const web0_pl_slot_t* value);
// The value of the strong handle `handle` into `out` (WEB0_PL_TAG_VALUE). A
// handle the plugin dropped, and one of a generation the slot no longer has,
// is WEB0_PL_ERR_CLOSED.
typedef web0_pl_status_t (*web0_pl_kept_t)(web0_pl_env_t env,
                                           web0_pl_handle_t handle,
                                           web0_pl_slot_t* out);
// Lets the strong handle go.
typedef void (*web0_pl_drop_keep_t)(web0_pl_env_t env,
                                    web0_pl_handle_t handle);
// A weak handle of `value`: it observes the value without keeping it, so V8
// may collect it while the plugin holds the handle.
typedef web0_pl_handle_t (*web0_pl_weak_ref_t)(web0_pl_env_t env,
                                               const web0_pl_slot_t* value);
// The value of the weak handle into `out`, WEB0_PL_TAG_NONE once JS collected
// it; WEB0_PL_ERR_CLOSED for a handle the plugin dropped.
typedef web0_pl_status_t (*web0_pl_weak_get_t)(web0_pl_env_t env,
                                               web0_pl_handle_t handle,
                                               web0_pl_slot_t* out);
// Lets the weak handle go.
typedef void (*web0_pl_drop_weak_t)(web0_pl_env_t env,
                                    web0_pl_handle_t handle);
// A JS function that runs `desc->call` with `desc->data`; `desc->drop` runs once
// JS has no function left, or when the context goes away. `out` is the slot of
// the value (WEB0_PL_TAG_VALUE).
typedef web0_pl_status_t (*web0_pl_create_fn_t)(
    web0_pl_env_t env,
    const web0_pl_closure_desc_t* desc,
    web0_pl_slot_t* out);

// Runs `desc->run` on a thread of the pool of the host, then `desc->drop`. On
// WEB0_PL_OK the host owns the descriptor and the drop runs exactly once; on
// any other status the plugin keeps its allocation.
typedef web0_pl_status_t (*web0_pl_spawn_blocking_t)(
    web0_pl_env_t env,
    const web0_pl_blocking_desc_t* desc);

// The bytes (0305).
//
// The build enables the V8 sandbox, where a backing store of an ArrayBuffer
// must live inside the sandbox address space: the host allocates the memory of
// a buffer the plugin fills, and V8 never takes a pointer of the plugin. The
// bytes of a value of JS cross to the plugin as a borrow for one call; a plugin
// that needs them longer pins the backing store.
//
// A pin is a word: 0 is no pin. `buf_unpin` releases a pin once, and the close
// of a context releases the ones left.

typedef uint64_t web0_pl_buf_pin_t;

// Allocates `len` zeroed bytes inside the sandbox and holds the store until
// `buf_commit` or `buf_abort`: `data` is where the plugin writes, null for a
// length of 0, and `token` names the allocation. The zeroing is the cost of
// handing the whole allocation to JS, which may read it before the plugin
// writes. A length past what V8 holds, and an allocation V8 refuses, are
// WEB0_PL_ERR_ARG.
typedef web0_pl_status_t (*web0_pl_buf_alloc_t)(web0_pl_env_t env,
                                                size_t len,
                                                uint8_t** data,
                                                uint64_t* token);
// Makes the allocation `token` into a `Uint8Array` of `len` bytes of `out`
// (WEB0_PL_TAG_VALUE); `len` must equal the allocated length, so the
// `ArrayBuffer` behind the view is no longer than what the plugin filled. On
// WEB0_PL_OK the host owns the bytes and frees them once JS is done with the
// value; on any other status the allocation is the one of the plugin still.
typedef web0_pl_status_t (*web0_pl_buf_commit_t)(web0_pl_env_t env,
                                                 uint64_t token,
                                                 size_t len,
                                                 web0_pl_slot_t* out);
// Frees an allocation that was not committed. An unknown token, and one that
// was committed, are a no-op.
typedef void (*web0_pl_buf_abort_t)(web0_pl_env_t env, uint64_t token);
// Allocates `len` bytes inside the sandbox, copies `data` into them and makes
// them a `Uint8Array` of `out`. A plugin that already holds its bytes uses this
// one copy instead of writing into the memory of the host. On WEB0_PL_OK the
// host owns the bytes; on any other status the plugin keeps its own.
typedef web0_pl_status_t (*web0_pl_buf_new_t)(web0_pl_env_t env,
                                              const uint8_t* data,
                                              size_t len,
                                              web0_pl_slot_t* out);
// Pins the backing store of the `ArrayBuffer` or the view `value`: `data` and
// `len` are its bytes for the life of the pin. A shared, detached, immutable or
// resizable buffer is WEB0_PL_ERR_ARG, and so is a store the call under way
// borrows exclusively. JS must not write the buffer while it is pinned, and no
// exclusive borrow may name the store meanwhile.
typedef web0_pl_status_t (*web0_pl_buf_pin_fn_t)(web0_pl_env_t env,
                                                 web0_pl_value_t value,
                                                 const uint8_t** data,
                                                 size_t* len,
                                                 web0_pl_buf_pin_t* pin);
// Releases the pin `pin` once; an unknown pin is a no-op.
typedef void (*web0_pl_buf_unpin_fn_t)(web0_pl_env_t env,
                                       web0_pl_buf_pin_t pin);

// The life of the bytes of a context. A value the plugin keeps past the call
// holds a reference: `buf_live` takes one, `buf_live_release` gives it back,
// and `buf_live_alive` answers 0 once the context closed and freed its stores.
// The reference outlives the context, so the check is safe after the close.
typedef struct web0_pl_buf_live web0_pl_buf_live_t;

// A reference to the life of the bytes of the context of `env`, 0 where the
// host cannot take one. The plugin releases it with `buf_live_release`.
typedef web0_pl_buf_live_t* (*web0_pl_buf_live_fn_t)(web0_pl_env_t env);
// Gives a reference back; a null reference is a no-op.
typedef void (*web0_pl_buf_live_release_fn_t)(web0_pl_buf_live_t* live);
// 1 while the bytes of the context live, 0 once it closed.
typedef int32_t (*web0_pl_buf_live_alive_fn_t)(const web0_pl_buf_live_t* live);

// The windows and the UI thread (1302).
//
// A plugin acts as what the host says it is: the main script is the host, a
// frame speaks for the window it is the page of, and a worker speaks for the
// window it belongs to. The identity is filled by the host from the context of
// the call, never by the plugin. Every window operation is asynchronous: the
// host answers a token, the UI thread runs the operation, and the next poll of
// the plugin takes the result with `call_take`. `caller_get` and `window_cap`
// are the two calls that answer at once: they are pure data of the context.

typedef int32_t web0_pl_caller_kind_t;
enum {
  // The startup script, which speaks for the application.
  WEB0_PL_CALLER_HOST = 0,
  // A frame of a page.
  WEB0_PL_CALLER_PAGE = 1,
  // A worker of the page.
  WEB0_PL_CALLER_WORKER = 2
};

// Who calls, as the host fills it. `window_id` is a hint the UI thread checks
// again: the window is resolved from the token of the frame, or the origin of
// the worker. `context` is an id of the process, not a pointer. `token_hi` and
// `token_lo` are the words of the frame token, or of the worker token where the
// host has one; both are 0 for the host. `origin` is borrowed for the call.
typedef struct web0_pl_caller_t {
  uint32_t abi_version;
  uint32_t struct_size;
  web0_pl_caller_kind_t kind;
  int64_t window_id;
  uint64_t context;
  uint64_t token_hi;
  uint64_t token_lo;
  web0_pl_str_t origin;
} web0_pl_caller_t;

// A rectangle in screen points, the same as `gfx::Rect`: the content area of a
// window.
typedef struct web0_pl_rect_t {
  int32_t x;
  int32_t y;
  int32_t width;
  int32_t height;
} web0_pl_rect_t;

typedef int32_t web0_pl_show_t;
enum {
  WEB0_PL_SHOW_NORMAL = 0,
  WEB0_PL_SHOW_MINIMIZED = 1,
  WEB0_PL_SHOW_MAXIMIZED = 2,
  WEB0_PL_SHOW_FULLSCREEN = 3
};

// What a window is doing, as the UI thread had it when the call or the event
// was made. A plain value: no version and no length.
typedef struct web0_pl_window_state_t {
  web0_pl_rect_t bounds;
  web0_pl_show_t show;
  // The window is above the others.
  int32_t on_top;
  // The window has the focus.
  int32_t focused;
} web0_pl_window_state_t;

// One window operation on its way to the UI thread. The host polls the plugin
// again once the operation is done; the waker may be a zero one, where the
// plugin asks for nothing and only the operation matters (`call_take` is then
// the way to hear nothing of it).
typedef struct web0_pl_call_t {
  uint32_t abi_version;
  uint32_t struct_size;
  web0_pl_waker_t waker;
} web0_pl_call_t;

// The token of one call the host runs, 0 for none: it names the slot the UI
// thread fills until `call_take`, `call_cancel` or the close of the context
// releases it. A token is never given twice.
typedef uint64_t web0_pl_call_token_t;

// What a call answers. `status` is a `web0_pl_status_t`; `code` is a platform
// error of the operation, 0 where there is none. `message` is borrowed for the
// `call_take` call alone: a plugin that keeps it copies it there.
typedef struct web0_pl_result_t {
  uint32_t abi_version;
  uint32_t struct_size;
  web0_pl_status_t status;
  int32_t code;
  int64_t window_id;
  uint32_t generation;
  // The capability set of the window the call made or read (1602).
  uint32_t cap;
  // The id of the subscription `window_on` made.
  uint64_t subscription;
  web0_pl_window_state_t state;
  web0_pl_str_t message;
} web0_pl_result_t;

// The shape of a window: the bits of `shape`, and the ones the caller wrote
// (`shape_have`) so a bit left out is the shape it comes up with, not false.
#define WEB0_PL_SHAPE_FRAMELESS (1u << 0)
#define WEB0_PL_SHAPE_TRANSPARENT (1u << 1)
#define WEB0_PL_SHAPE_ON_TOP (1u << 2)
#define WEB0_PL_SHAPE_FULLSCREEN (1u << 3)
#define WEB0_PL_SHAPE_RESIZABLE (1u << 4)
#define WEB0_PL_SHAPE_DECORATED (1u << 5)
#define WEB0_PL_SHAPE_ACCEPT_EVENTS (1u << 6)
#define WEB0_PL_SHAPE_FORWARD_MOUSE (1u << 7)
// The window takes the keyboard focus. A window that cannot stays out of the
// key chain of the system (1303).
#define WEB0_PL_SHAPE_FOCUSABLE (1u << 8)

// The presets of `open` (1303): one number stands for a combination of the
// shape bits, and a switch the caller wrote overrides the bit of the preset.
// A preset that asks what the platform cannot make is refused, never dropped.
typedef int32_t web0_pl_mode_t;
enum {
  // Decorated, resizable, in the task bar.
  WEB0_PL_MODE_NORMAL = 0,
  // No title bar and no border.
  WEB0_PL_MODE_FRAMELESS = 1,
  // Frameless, and the desktop shows through.
  WEB0_PL_MODE_TRANSPARENT = 2,
  // Frameless, above the others, and out of the task bar.
  WEB0_PL_MODE_TOOL = 3,
  // Frameless, transparent, above the others, and out of the task bar.
  WEB0_PL_MODE_PET = 4,
  // The whole screen.
  WEB0_PL_MODE_FULLSCREEN = 5
};

typedef int32_t web0_pl_trust_t;
enum {
  // An application window: the app's own pages, and a privileged shape.
  WEB0_PL_TRUST_APP = 0,
  // A web window: any URL, and always an ordinary shape (1602).
  WEB0_PL_TRUST_WEB = 1
};

typedef int32_t web0_pl_nav_t;
enum {
  // A top level navigation that leaves the trusted origins goes to the
  // browser of the system.
  WEB0_PL_NAV_EXTERNAL = 0,
  WEB0_PL_NAV_DENY = 1,
  WEB0_PL_NAV_ALLOW = 2
};

// What `window_create` asks for. `bounds` is the content size it wants: a side
// of 0 is the default of the config, and the position is ignored (the client
// places a new window). `cap` is what a caller with the window in hand may do
// with it, never more than the caller holds.
//
// The fields behind `cap` came with 0x00010008 (1303). A side reads one once
// the struct is long enough to hold it:
//
//   WEB0_PL_FIELD_END(web0_pl_window_options_t, min_width) <= options->struct_size
//
// `mode` is one of the WEB0_PL_MODE_* presets, expanded by the host; the
// switches of the caller live in `shape` and `shape_have` as before. A side of
// `min_*`/`max_*` that is 0 or less keeps the default. `x` and `y` are the
// content origin, in screen points, where `center` is 0; `center` puts the
// window in the middle of the screen, which is the default. `title` is the
// text of the title bar until the page has one of its own. `background` packs
// the color the window shows under the page as 0xRRGGBBAA, where
// `has_background` says the caller wrote one. `show` of 0 keeps the window off
// the screen; a script shows it after `ready`. `parent` is the id of the
// window this one belongs above, 0 for none.
typedef struct web0_pl_window_options_t {
  uint32_t abi_version;
  uint32_t struct_size;
  web0_pl_str_t url;
  web0_pl_rect_t bounds;
  web0_pl_trust_t trust;
  web0_pl_nav_t nav;
  uint32_t shape;
  uint32_t shape_have;
  uint32_t cap;
  // Since 0x00010008.
  web0_pl_mode_t mode;
  int32_t min_width;
  int32_t min_height;
  int32_t max_width;
  int32_t max_height;
  int32_t x;
  int32_t y;
  int32_t center;
  web0_pl_str_t title;
  uint32_t background;
  int32_t has_background;
  int32_t skip_taskbar;
  int32_t show;
  int64_t parent;
} web0_pl_window_options_t;

// The capabilities of the platform, the bits of `window_cap`: a shape a build
// cannot make is refused with WEB0_PL_ERR_UNSUPPORTED, never dropped.
#define WEB0_PL_WINCAP_MULTI_WINDOW (1u << 0)
#define WEB0_PL_WINCAP_FRAMELESS (1u << 1)
#define WEB0_PL_WINCAP_TRANSPARENT (1u << 2)
#define WEB0_PL_WINCAP_ON_TOP (1u << 3)
#define WEB0_PL_WINCAP_SKIP_TASKBAR (1u << 4)
#define WEB0_PL_WINCAP_IGNORE_MOUSE (1u << 5)
#define WEB0_PL_WINCAP_FORWARD_MOUSE (1u << 6)
#define WEB0_PL_WINCAP_MOVE (1u << 7)
#define WEB0_PL_WINCAP_DRAG (1u << 8)
#define WEB0_PL_WINCAP_TRAY (1u << 9)
// The runtime shape: a window changes its transparent, on-top, mouse, resize,
// fullscreen and decoration bits after it came up.
#define WEB0_PL_WINCAP_LIVE_SHAPE (1u << 10)
// Show and hide a window that is there.
#define WEB0_PL_WINCAP_SHOW_HIDE (1u << 11)

// What a window event is. The mask of `window_on` holds the bits of the kinds
// it wants; WEB0_PL_EVENT_ALL is every kind of this ABI. The kinds behind
// HIDDEN came with 0x00010008 (1303): a bit of them in a mask a host of
// 0x00010007 reads is refused as one it does not know.
typedef int32_t web0_pl_event_kind_t;
enum {
  WEB0_PL_EVENT_MOVED = 0,
  WEB0_PL_EVENT_RESIZED = 1,
  WEB0_PL_EVENT_FOCUSED = 2,
  WEB0_PL_EVENT_BLURRED = 3,
  WEB0_PL_EVENT_CLOSED = 4,
  WEB0_PL_EVENT_SHOWN = 5,
  WEB0_PL_EVENT_HIDDEN = 6,
  // The first document of the window finished loading. A window of `show: 0`
  // is shown after this one.
  WEB0_PL_EVENT_READY = 7,
  // The user, the system or the close box asked the window to close. A
  // subscriber may keep the window open: the host of a builtin module hands
  // the callback a function that prevents the close, and the window stays
  // where any of them called it before every callback had run, or two seconds
  // had passed. Nobody prevents it, the window closes, and CLOSED follows.
  WEB0_PL_EVENT_CLOSE = 8,
  // The text of the title bar changed.
  WEB0_PL_EVENT_TITLE = 9,
  // The page of the window stopped answering.
  WEB0_PL_EVENT_UNRESPONSIVE = 10
};

#define WEB0_PL_EVENT_ALL 0x7ffu

typedef struct web0_pl_event_t {
  web0_pl_event_kind_t kind;
  int64_t window_id;
  uint32_t generation;
  // The state of the window at the moment of the event.
  web0_pl_window_state_t state;
} web0_pl_event_t;

// One event of a window, on the thread of the context that subscribed. `data`
// is what the plugin keeps of the subscription; `env` is the env of the
// context, and an exception it throws is caught and logged.
typedef void (*web0_pl_event_cb_t)(web0_pl_env_t env,
                                   void* data,
                                   const web0_pl_event_t* event);

// Work of the plugin on the UI thread: `run` calls neither V8 nor the host,
// and its status is the one of the call. `drop(data)` frees the allocation of
// the plugin exactly once: on the UI thread where `run` ran, and on the thread
// of the context where it never did.
typedef web0_pl_status_t (*web0_pl_ui_run_t)(void* data);

typedef struct web0_pl_ui_task_t {
  uint32_t abi_version;
  uint32_t struct_size;
  void* data;
  web0_pl_ui_run_t run;
  web0_pl_drop_t drop;
} web0_pl_ui_task_t;

// The identity of the caller of an entry, into `out`.
typedef web0_pl_status_t (*web0_pl_caller_get_t)(web0_pl_env_t env,
                                                 web0_pl_caller_t* out);
// The capabilities of the platform of this build, the bits of
// WEB0_PL_WINCAP_*, into `out`.
typedef web0_pl_status_t (*web0_pl_window_cap_t)(web0_pl_env_t env,
                                                 uint32_t* out);
// The window operations. `caller` is the identity `caller_get` answered, and
// the host checks it again on the UI thread. `call` may be NULL where the
// plugin asks for nothing; `out_token` is filled on WEB0_PL_OK.
typedef web0_pl_status_t (*web0_pl_window_create_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    const web0_pl_window_options_t* options,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_close_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_show_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_hide_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_bounds_get_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_bounds_set_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_rect_t* bounds,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_move_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    int32_t x,
    int32_t y,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_drag_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_ignore_mouse_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    int32_t ignore,
    int32_t forward,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_shape_set_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    uint32_t shape,
    uint32_t shape_have,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
// Subscribes to the events of a window: `kind_mask` holds the bits of the
// kinds, `cb` is the function of the context, and `drop` frees `data` once.
// The subscription is answered at once: `out_token` is 0 and `call` is not
// read. The UI thread checks the identity after the call, and a refusal drops
// `data` on the thread of the context without an event. `window_off` stops
// the events, and the close of the window does too, after `closed` went out.
typedef web0_pl_status_t (*web0_pl_window_on_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    uint32_t kind_mask,
    web0_pl_event_cb_t cb,
    void* data,
    web0_pl_drop_t drop,
    const web0_pl_call_t* call,
    uint64_t* out_subscription,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_off_t)(web0_pl_env_t env,
                                                 const web0_pl_caller_t* caller,
                                                 uint64_t subscription);
// Runs `task` on the UI thread. `task` is the one of the plugin on WEB0_PL_OK,
// and the plugin keeps it, and frees it, on any other status.
typedef web0_pl_status_t (*web0_pl_ui_post_t)(web0_pl_env_t env,
                                              const web0_pl_caller_t* caller,
                                              const web0_pl_ui_task_t* task,
                                              const web0_pl_call_t* call,
                                              web0_pl_call_token_t* out_token);
// Takes the result of the call `token` into `out`. WEB0_PL_PENDING leaves the
// slot with the host and the plugin polls again; any other status releases it,
// and the token names nothing from then on. A cancelled call answers
// WEB0_PL_ERR_CLOSED.
typedef web0_pl_status_t (*web0_pl_call_take_t)(web0_pl_env_t env,
                                                web0_pl_call_token_t token,
                                                web0_pl_result_t* out);
// Lets the call `token` go: the UI thread may run the operation still, and its
// result goes nowhere. An unknown token is a no-op.
typedef void (*web0_pl_call_cancel_t)(web0_pl_env_t env,
                                      web0_pl_call_token_t token);

// The window operations of 0x00010008 (1303), appended after the callbacks of
// 0x00010007. A table that ends before one of them answers WEB0_PL_ERR_ABI to
// it, and the groups above work as they did. What a call answers rides in the
// result: the text of `window_title_get` is the `message` of it, borrowed for
// the `call_take` call alone.
typedef web0_pl_status_t (*web0_pl_window_title_get_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_title_set_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    web0_pl_str_t title,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_focus_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_minimize_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_maximize_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
typedef web0_pl_status_t (*web0_pl_window_restore_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);
// One round trip that changes what it names and leaves the rest alone: a null
// `bounds` keeps the content area, a `title` with a null `data` keeps the
// text, and a `shape_have` of 0 keeps the shape. The shape bits ask for the
// `win:shape` capability next to `win:write`; a caller that lacks either has
// the whole call refused.
typedef web0_pl_status_t (*web0_pl_window_set_t)(
    web0_pl_env_t env,
    const web0_pl_caller_t* caller,
    int64_t window_id,
    const web0_pl_rect_t* bounds,
    const web0_pl_str_t* title,
    uint32_t shape,
    uint32_t shape_have,
    const web0_pl_call_t* call,
    web0_pl_call_token_t* out_token);

// What the host offers. The groups are appended card by card: registration
// here, then the values and exceptions, the handles, the buffers, the pool of
// the async work, the windows and the UI thread, the callbacks, the channels
// and the methods, and the fast call last.
struct web0_pl_host_t {
  uint32_t abi_version;
  uint32_t struct_size;
  // Registration, called from `register_fn` of a plugin, once per process.
  // The host answers WEB0_PL_ERR_ARG to a descriptor it refuses.
  web0_pl_add_fn_t add_fn;
  web0_pl_add_obj_t add_obj;
  // The values and the exceptions (0303).
  web0_pl_key_intern_t key_intern;
  web0_pl_obj_new_t obj_new;
  web0_pl_obj_get_t obj_get;
  web0_pl_obj_set_t obj_set;
  web0_pl_arr_new_t arr_new;
  web0_pl_arr_get_t arr_get;
  web0_pl_arr_set_t arr_set;
  web0_pl_throw_t throw_error;
  // The handles (0304).
  web0_pl_own_new_t own_new;
  web0_pl_own_take_t own_take;
  web0_pl_borrow_t borrow;
  web0_pl_attach_t attach;
  web0_pl_attached_t attached;
  web0_pl_keep_t keep;
  web0_pl_kept_t kept;
  web0_pl_drop_keep_t drop_keep;
  web0_pl_weak_ref_t weak_ref;
  web0_pl_weak_get_t weak_get;
  web0_pl_drop_weak_t drop_weak;
  web0_pl_create_fn_t create_fn;
  // The bytes (0305).
  web0_pl_buf_alloc_t buf_alloc;
  web0_pl_buf_commit_t buf_commit;
  web0_pl_buf_abort_t buf_abort;
  web0_pl_buf_new_t buf_new;
  web0_pl_buf_pin_fn_t buf_pin;
  web0_pl_buf_unpin_fn_t buf_unpin;
  // The life of the bytes of a context (0305).
  web0_pl_buf_live_fn_t buf_live;
  web0_pl_buf_live_release_fn_t buf_live_release;
  web0_pl_buf_live_alive_fn_t buf_live_alive;
  // The pool of the host (0306).
  web0_pl_spawn_blocking_t spawn_blocking;
  // The windows and the UI thread (1302). A table that ends before these
  // answers WEB0_PL_ERR_ABI to every one of them: the host still takes the
  // plugins of the groups above.
  web0_pl_caller_get_t caller_get;
  web0_pl_window_cap_t window_cap;
  web0_pl_window_create_t window_create;
  web0_pl_window_close_t window_close;
  web0_pl_window_show_t window_show;
  web0_pl_window_hide_t window_hide;
  web0_pl_window_bounds_get_t window_bounds_get;
  web0_pl_window_bounds_set_t window_bounds_set;
  web0_pl_window_move_t window_move;
  web0_pl_window_drag_t window_drag;
  web0_pl_window_ignore_mouse_t window_ignore_mouse;
  web0_pl_window_shape_set_t window_shape_set;
  web0_pl_window_on_t window_on;
  web0_pl_window_off_t window_off;
  web0_pl_ui_post_t ui_post;
  web0_pl_call_take_t call_take;
  web0_pl_call_cancel_t call_cancel;
  // The callbacks, the channels and the methods (0308). A table that ends
  // before these answers WEB0_PL_ERR_ABI to every one of them, and the groups
  // above work as they did.
  web0_pl_value_call_t value_call;
  web0_pl_channel_new_t channel_new;
  web0_pl_channel_call_t channel_call;
  web0_pl_channel_emit_t channel_emit;
  web0_pl_channel_drop_t channel_drop;
  web0_pl_add_method_t add_method;
  // The window operations of 0x00010008 (1303). A table that ends before
  // these answers WEB0_PL_ERR_ABI to every one of them, and the groups above
  // work as they did.
  web0_pl_window_title_get_t window_title_get;
  web0_pl_window_title_set_t window_title_set;
  web0_pl_window_focus_t window_focus;
  web0_pl_window_minimize_t window_minimize;
  web0_pl_window_maximize_t window_maximize;
  web0_pl_window_restore_t window_restore;
  web0_pl_window_set_t window_set;
  // The fast call (0307). A table that ends before it carries no fast entry,
  // and the groups above work as they did.
  web0_pl_fast_env_of_t fast_env_of;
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
