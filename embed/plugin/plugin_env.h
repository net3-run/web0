#ifndef WEB0_PLUGIN_PLUGIN_ENV_H_
#define WEB0_PLUGIN_PLUGIN_ENV_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/compiler_specific.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-maybe.h"
#include "v8/include/v8-primitive.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

struct PluginFunction;

// The text of a key of the process, empty where the id is not one. The bytes
// live as long as the process, so the view outlives every call that reads it.
std::string_view KeyText(uint32_t id);

// The bytes the string slots of one call hold (0303). A text is written once
// into a page of the arena and read where it lies: a page never moves, so the
// view of a text outlives the call of the V8 API that wrote it, and the end of
// a call only moves the cursor back. The pages stay for the next call, so a
// steady stream of calls that fit a page allocates nothing.
class TextArena {
 public:
  TextArena();
  TextArena(const TextArena&) = delete;
  TextArena& operator=(const TextArena&) = delete;
  ~TextArena();

  // Where a call starts in the arena: the page and the bytes used of it.
  struct Mark {
    size_t page = 0;
    size_t at = 0;
  };

  // The UTF-8 bytes of `value`, written into the arena.
  std::string_view Add(v8::Isolate* isolate, v8::Local<v8::String> value);
  // Bytes already in UTF-8, kept as they are.
  std::string_view Add(std::string_view bytes);

  Mark mark() const { return Mark{page_, used_}; }
  // Moves the cursor back: the pages past the one of `mark` go, and a page a
  // text longer than one made goes back to the fixed size with it.
  void Reset(Mark mark);
  // Lets the pages go: the context is closing.
  void Clear() {
    page_li_.clear();
    page_ = 0;
    used_ = 0;
  }

 private:
  // The bytes a page holds before the cursor moves on; a longer text gets a
  // page of its own, and the pages are reused when the cursor comes back.
  static constexpr size_t kPageBytes = 64 * 1024;

  // The bytes of `len` at the cursor, on the page that will hold them.
  char* Reserve(size_t len);

  std::deque<std::vector<char>> page_li_;
  // The page the cursor is on and the bytes used of it.
  size_t page_ = 0;
  size_t used_ = 0;
};

// The table of the host, the same for the process: registration and the group
// of the values and exceptions (0303).
const web0_pl_host_t* PluginHostTable();

// Where a value comes from, for the message of a TypeError or a RangeError:
// the argument of a function, the property of an object, the element of an
// array, or the value a function of the page answered with. The text is made
// only where a value does not fit.
class Place {
 public:
  static Place Argument(const PluginFunction& fn, uint32_t at);
  static Place Property(uint32_t key);
  static Place Element(uint32_t at);
  // The value of a call of a function of the page (0308): no signature names
  // it, so a value that does not fit has the text of the call alone.
  static Place Return();

  // The text of the place: `add: the argument "a"`, `the property "x"`,
  // `the element 0`, `the value of the call of a function`.
  std::string text() const;

 private:
  enum class Kind { kArgument, kProperty, kElement, kReturn };

  Kind kind_ = Kind::kElement;
  const PluginFunction* fn_ = nullptr;
  uint32_t id_ = 0;
};

// Converts `value` to a slot of `tag`. Null and undefined become NONE; a value
// that does not fit throws the exception on the isolate and returns false.
bool SlotFromValue(web0_pl_env_t env,
                   v8::Local<v8::Value> value,
                   web0_pl_tag_t tag,
                   const Place& place,
                   web0_pl_slot_t* slot);

// The JS value of a slot, empty where the slot holds nothing that crosses.
v8::MaybeLocal<v8::Value> ValueFromSlot(web0_pl_env_t env,
                                        const web0_pl_slot_t& slot);

// The word a value crosses as: the internal representation of the local
// handle of this build.
web0_pl_value_t ValueWord(v8::Local<v8::Value> value);

// The word of a value, back as a handle.
inline v8::Local<v8::Value> LocalOfWord(web0_pl_value_t word) {
  static_assert(sizeof(v8::Local<v8::Value>) == sizeof(web0_pl_value_t));
  v8::Local<v8::Value> value;
  UNSAFE_BUFFERS(std::memcpy(&value, &word, sizeof(value)));
  return value;
}

// The empty slot, and the slot of a value of the call. Null and undefined are
// no value of a slot; a value that crosses as one is.
inline web0_pl_slot_t NoneSlot() {
  web0_pl_slot_t slot = {};
  slot.tag = WEB0_PL_TAG_NONE;
  return slot;
}

inline web0_pl_slot_t ValueSlot(web0_pl_value_t word) {
  web0_pl_slot_t slot = {};
  slot.tag = WEB0_PL_TAG_VALUE;
  slot.u.val = word;
  return slot;
}

// The name of the JS type of `value`, for the message of a TypeError.
std::string_view TypeName(v8::Local<v8::Value> value);
// The message of a value that does not fit: `add: the argument "a" wants
// number, got string`.
std::string WantText(std::string_view label,
                     std::string_view want,
                     std::string_view got);
// The message of a value outside what the tag holds.
std::string RangeText(std::string_view label, std::string_view tag);

// The bytes of an `ArrayBuffer` or one of its views: the store, the offset and
// the length of the value. A shared buffer is refused both ways: another thread
// may change its bytes under a shared borrow, and an exclusive borrow of it is
// no exclusive borrow at all. `writable` also refuses a buffer the plugin may not
// write in place: a detached one, an immutable one and one JS may resize.
struct BufferBytes {
  std::shared_ptr<v8::BackingStore> store;
  size_t offset = 0;
  size_t len = 0;
};

// Reads the bytes of `value`, where they are a store this call may keep.
bool BytesOf(v8::Local<v8::Value> value, bool writable, BufferBytes* out);
// The first byte of a buffer, null for an empty one.
const uint8_t* DataOf(const BufferBytes& bytes);

// The entries of the host table of this ABI (0303, 0304, 0305, 1302, 0308),
// one function each and one file each: the table in plugin_env.cc names them.
web0_pl_value_t ObjNew(web0_pl_env_t env);
web0_pl_value_t ArrNew(web0_pl_env_t env, uint32_t len);
web0_pl_status_t ObjGet(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        web0_pl_tag_t tag,
                        web0_pl_slot_t* out);
web0_pl_status_t ObjSet(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        const web0_pl_slot_t* value);
web0_pl_status_t ArrGetBatch(web0_pl_env_t env,
                             web0_pl_value_t arr,
                             uint32_t at,
                             web0_pl_tag_t tag,
                             web0_pl_slot_t* out,
                             uint32_t len);
web0_pl_status_t ArrGet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        web0_pl_tag_t tag,
                        web0_pl_slot_t* out);
web0_pl_status_t ArrSetBatch(web0_pl_env_t env,
                             web0_pl_value_t arr,
                             uint32_t at,
                             const web0_pl_slot_t* value_li,
                             uint32_t len);
web0_pl_status_t ArrSet(web0_pl_env_t env,
                        web0_pl_value_t arr,
                        uint32_t at,
                        const web0_pl_slot_t* value);
void ThrowError(web0_pl_env_t env,
                web0_pl_err_kind_t kind,
                const char* message,
                size_t message_len,
                const char* class_name,
                size_t class_name_len,
                int32_t code,
                int32_t has_code);
web0_pl_status_t OwnNew(web0_pl_env_t env,
                        const void* type_id,
                        void* box,
                        size_t external_size,
                        web0_pl_slot_t* out);
web0_pl_status_t OwnTake(web0_pl_env_t env,
                         web0_pl_value_t value,
                         const void* type_id,
                         void** out);
web0_pl_status_t BorrowAt(web0_pl_env_t env,
                          web0_pl_value_t value,
                          const void* type_id,
                          int32_t exclusive,
                          void** out);
web0_pl_status_t Attach(web0_pl_env_t env,
                        web0_pl_value_t obj,
                        uint32_t key,
                        const web0_pl_slot_t* value);
web0_pl_status_t Attached(web0_pl_env_t env,
                          web0_pl_value_t obj,
                          uint32_t key,
                          web0_pl_slot_t* out);
web0_pl_handle_t Keep(web0_pl_env_t env, const web0_pl_slot_t* value);
web0_pl_status_t Kept(web0_pl_env_t env,
                      web0_pl_handle_t handle,
                      web0_pl_slot_t* out);
void DropKeep(web0_pl_env_t env, web0_pl_handle_t handle);
web0_pl_handle_t WeakRef(web0_pl_env_t env, const web0_pl_slot_t* value);
web0_pl_status_t WeakGet(web0_pl_env_t env,
                         web0_pl_handle_t handle,
                         web0_pl_slot_t* out);
void DropWeak(web0_pl_env_t env, web0_pl_handle_t handle);
web0_pl_status_t CreateFn(web0_pl_env_t env,
                          const web0_pl_closure_desc_t* desc,
                          web0_pl_slot_t* out);
web0_pl_status_t BufAlloc(web0_pl_env_t env,
                          size_t len,
                          uint8_t** data,
                          uint64_t* token);
web0_pl_status_t BufCommit(web0_pl_env_t env,
                           uint64_t token,
                           size_t len,
                           web0_pl_slot_t* out);
void BufAbort(web0_pl_env_t env, uint64_t token);
web0_pl_status_t BufNew(web0_pl_env_t env,
                        const uint8_t* data,
                        size_t len,
                        web0_pl_slot_t* out);
web0_pl_status_t BufPin(web0_pl_env_t env,
                        web0_pl_value_t value,
                        const uint8_t** data,
                        size_t* len,
                        web0_pl_buf_pin_t* pin);
void BufUnpin(web0_pl_env_t env, web0_pl_buf_pin_t pin);
web0_pl_buf_live_t* BufLive(web0_pl_env_t env);
void BufLiveRelease(web0_pl_buf_live_t* live);
int32_t BufLiveAlive(const web0_pl_buf_live_t* live);
web0_pl_status_t SpawnBlocking(web0_pl_env_t env,
                               const web0_pl_blocking_desc_t* desc);
web0_pl_status_t CallerGet(web0_pl_env_t env, web0_pl_caller_t* out);
web0_pl_status_t WindowCap(web0_pl_env_t env, uint32_t* out);
web0_pl_status_t WindowOpEntry(web0_pl_env_t env,
                               const web0_pl_window_op_t* raw,
                               const web0_pl_call_t* call,
                               web0_pl_call_token_t* out_token);
web0_pl_status_t UiPost(web0_pl_env_t env,
                        const web0_pl_caller_t* caller,
                        const web0_pl_ui_task_t* task,
                        const web0_pl_call_t* call,
                        web0_pl_call_token_t* out_token);
web0_pl_status_t CallTake(web0_pl_env_t env,
                          web0_pl_call_token_t token,
                          web0_pl_result_t* out);
void CallCancel(web0_pl_env_t env, web0_pl_call_token_t token);
web0_pl_status_t ValueCall(web0_pl_env_t env,
                           const web0_pl_slot_t* fn,
                           const web0_pl_slot_t* recv,
                           const web0_pl_slot_t* arg_li,
                           uint32_t argc,
                           web0_pl_tag_t ret_tag,
                           web0_pl_slot_t* ret,
                           web0_pl_str_t* thrown_message);
web0_pl_status_t ChannelNew(web0_pl_env_t env,
                            const web0_pl_slot_t* fn,
                            uint64_t* out_id);
web0_pl_status_t ChannelCall(uint64_t id,
                             const web0_pl_channel_desc_t* desc,
                             web0_pl_waker_t waker);
web0_pl_status_t ChannelEmit(uint64_t id,
                             const web0_pl_channel_desc_t* desc);
void ChannelDrop(uint64_t id);

}  // namespace web0

#endif  // WEB0_PLUGIN_PLUGIN_ENV_H_
