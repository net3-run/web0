#ifndef WEB0_PLUGIN_HANDLE_H_
#define WEB0_PLUGIN_HANDLE_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

#include "v8/include/v8-external-memory-accounter.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-persistent-handle.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

class PluginHandle;

// The parts of a handle, one machine word, 0 for none:
//
//   | generation:44 | slot + 1:20 |
//
// A generation starts at a random value of the process, so a handle of another
// context, or one of an entry that was reused, names no value: the chance of it
// matching one that was issued is 2^-44.
inline constexpr uint64_t kHandleSlotBits = 20;
inline constexpr uint64_t kHandleSlotMask = (uint64_t{1} << kHandleSlotBits) - 1;
inline constexpr uint64_t kHandleGenerationMask =
    (uint64_t{1} << (64 - kHandleSlotBits)) - 1;
// The greatest slot of a table, and the null of a slot of none.
inline constexpr size_t kMaxHandleSlot =
    static_cast<size_t>(kHandleSlotMask - 1);
inline constexpr size_t kNoHandleSlot = static_cast<size_t>(-1);

constexpr uint64_t PackHandle(size_t at, uint64_t generation) {
  return ((generation & kHandleGenerationMask) << kHandleSlotBits) |
         (static_cast<uint64_t>(at) + 1);
}

// The slot of a handle, [kNoHandleSlot] for 0.
constexpr size_t HandleSlotOf(uint64_t handle) {
  const uint64_t low = handle & kHandleSlotMask;
  return low == 0 ? kNoHandleSlot : static_cast<size_t>(low - 1);
}

constexpr uint64_t HandleGeneration(uint64_t handle) {
  return handle >> kHandleSlotBits;
}

// The generation of an entry after the one before it: never the same.
constexpr uint64_t NextGeneration(uint64_t generation) {
  return (generation + 1) & kHandleGenerationMask;
}

// Whether `handle` names the entry `at` of the table of `entries` with that
// generation.
constexpr bool HandleIs(uint64_t handle,
                        size_t entries,
                        size_t at,
                        uint64_t generation) {
  return at < entries && at <= kMaxHandleSlot &&
         HandleSlotOf(handle) == at && HandleGeneration(handle) == generation;
}

// One slot of the table of a context: the value of a resource the plugin gave
// to JS, or the closure of a JS function it made from one of its own. The
// wrapper object of V8 holds the address of its slot in an internal field, so
// the slot keeps that address until the weak callback of the wrapper takes it:
// two passes, the first resets the handle, the second drops the value.
struct HandleSlot {
  enum class Kind { kResource, kClosure };

  // The table the slot belongs to, null once the context let its state go: the
  // callback of the wrapper then only takes the memory of the slot.
  PluginHandle* owner = nullptr;
  // Where the slot sits in the table, for the callback that takes it out.
  size_t at = 0;
  Kind kind = Kind::kResource;
  // Whether the value is gone already: the context closed it, or the callback of
  // its wrapper took it. A wrapper may outlive the context that made it, so a
  // closed slot stays alive as long as the object does.
  bool closed = false;
  // The type of a resource, null for a closure.
  const void* type_id = nullptr;
  // The value of the plugin: the box of a resource, the data of a closure, which
  // may be null.
  void* data = nullptr;
  // The drop of `data`, which runs once, and the bytes the value holds outside
  // the heap of V8 while the accounting carries them.
  web0_pl_drop_t drop = nullptr;
  size_t external_size = 0;
  bool accounted = false;
  // The borrows of the call under way: the count of the shared ones, and the
  // one exclusive borrow. The host gives them all back when the call ends.
  int32_t shared = 0;
  bool exclusive = false;
  // The call of a closure.
  web0_pl_closure_call_t call = nullptr;
  // The wrapper object, weak once the plugin holds none of it.
  v8::Global<v8::Object> wrapper;
};

// The handles of one context: the slots of the resources and the closures, the
// strong and the weak handles of values of JS, and the private slots of
// objects. It lives on the thread of the isolate of the context.
class PluginHandle {
 public:
  explicit PluginHandle(v8::Isolate* isolate);
  PluginHandle(const PluginHandle&) = delete;
  PluginHandle& operator=(const PluginHandle&) = delete;
  ~PluginHandle();

  // The account of the bytes the resources hold outside the heap of V8.
  v8::ExternalMemoryAccounter& memory() { return memory_; }
  v8::Isolate* isolate() const { return isolate_; }

  // The callback of the methods of a resource (0308): the context of a page
  // installs it, and the template of a type calls it with the descriptor of a
  // method as its data. A handle table without one holds no type with methods.
  void set_method_callback(v8::FunctionCallback callback) {
    method_callback_ = callback;
  }

  // The slot behind `value`, where it is a live wrapper of this context; null
  // for any other value, however it looks. The type of the slot is not checked.
  HandleSlot* SlotOf(v8::Local<v8::Value> value) const;

  // The slot of the wrapper `value`, where it holds the type `type_id`; null
  // where it is another type, or no live wrapper of this context at all.
  HandleSlot* ResourceOf(v8::Local<v8::Value> value,
                         const void* type_id) const;

  // The slot of a resource, with no wrapper object yet: the callback of the
  // wrapper takes it, and the tests of the table take one without one. The bytes
  // of the value enter the accounting of the isolate, which is why the table of a
  // test reports none.
  HandleSlot* AddSlot(HandleSlot::Kind kind,
                      const void* type_id,
                      void* data,
                      size_t bytes,
                      web0_pl_drop_t drop);

  // The wrapper object of `data` of the type `type_id`, with `bytes` of
  // external memory reported to V8 and `drop` for the data. Empty where V8 makes
  // no object of ours, or where the bytes are past what a value may report.
  v8::MaybeLocal<v8::Object> NewResource(v8::Local<v8::Context> context,
                                        const void* type_id,
                                        void* data,
                                        size_t bytes,
                                        web0_pl_drop_t drop);

  // The JS function of the closure `desc`: `callback` is the one the host calls
  // with the slot of the closure as its data. Empty where V8 makes no function.
  v8::MaybeLocal<v8::Value> NewFunction(v8::Local<v8::Context> context,
                                       const web0_pl_closure_desc_t& desc,
                                       v8::FunctionCallback callback);

  // The data of `slot` goes back to the plugin, which drops it: the bytes of
  // the value leave the accounting, and the slot names no value from here on
  // (its wrapper object stays, and a second take or a borrow is
  // WEB0_PL_ERR_CLOSED). WEB0_PL_ERR_CLOSED where the data is gone,
  // WEB0_PL_ERR_BORROW where the call under way borrows the slot.
  web0_pl_status_t Take(HandleSlot& slot, void** out);

  // The data of `slot` for the call under way. A borrow that conflicts with the
  // ones the call took answers WEB0_PL_ERR_BORROW, so a plugin that takes a
  // resource twice refuses instead of aliasing it. A closed slot is
  // WEB0_PL_ERR_CLOSED.
  web0_pl_status_t Borrow(HandleSlot& slot, bool exclusive, void** out);

  // The marks of the borrows of one call: the host takes one before an entry
  // runs and gives it back after, so every borrow of the call is released, one
  // of a call that threw too.
  size_t EnterCall();
  void LeaveCall(size_t mark);

  // The private slot `key` of the context, from the text the key was interned
  // with. JS cannot enumerate, read or write it.
  v8::MaybeLocal<v8::Private> PrivateOf(v8::Local<v8::Context> context,
                                        uint32_t key,
                                        std::string_view text);

  // Keeps `value` for the context, strong or weak, and answers its handle; 0
  // where the table cannot keep it. A weak handle observes the value without
  // keeping it.
  web0_pl_handle_t Keep(v8::Local<v8::Value> value, bool weak);

  // The value of `handle` of the kind asked, empty where a weak value is gone.
  // WEB0_PL_ERR_CLOSED for a handle the plugin dropped, one of a generation the
  // slot no longer has, or one of the other kind.
  web0_pl_status_t GetKept(web0_pl_handle_t handle,
                           bool weak,
                           v8::Local<v8::Value>* out);
  // Lets `handle` go; a handle of another kind, or one that is closed already,
  // is left alone.
  void Drop(web0_pl_handle_t handle, bool weak);

  // Lets the state of the context go: the closures, then the resources, then
  // the handles and the private keys, in that order. The memory of a slot stays
  // with the wrapper object of its value, which a context of the same isolate
  // may hold still: the callback of the wrapper frees it. `isolate` is the one of
  // the context, where the V8 API is still allowed.
  void Close(v8::Isolate* isolate);

  // The weak callback of a wrapper: the first pass resets the handle and asks
  // for the second one, which drops the value and takes the memory of the slot.
  static void OnWrapperGone(const v8::WeakCallbackInfo<HandleSlot>& info);

 private:
  // The wrapper object's internal field: the address of the slot, tagged apart
  // from the other embedder data of the process (the context of a plugin is 2).
  static constexpr v8::EmbedderDataTypeTag kSlotTag = 3;
  // The greatest count of shared borrows of one value in a call.
  static constexpr int32_t kMaxShared = 0x00ffffff;

  // One value of JS the plugin keeps.
  struct GlobalSlot {
    uint64_t generation = 0;
    bool weak = false;
    bool used = false;
    // The value: the global of a strong handle goes with the context, a weak
    // one goes when V8 collects the value.
    v8::Global<v8::Value> value;
  };

  // The borrow of one slot by the call under way.
  struct CallBorrow {
    HandleSlot* slot;
    bool exclusive;
  };

  // The entry of `handle`, where it is of this context and of the kind asked.
  GlobalSlot* EntryOf(web0_pl_handle_t handle, bool weak);
  // The bytes of a value leave the accounting of V8, once.
  void Unaccount(HandleSlot& slot, v8::Isolate* isolate);
  // Drops the value of a slot and takes its bytes out of the accounting, once.
  void ReleaseData(HandleSlot& slot, v8::Isolate* isolate);
  // Takes a slot out of the table and frees it.
  void Erase(HandleSlot& slot);
  v8::MaybeLocal<v8::ObjectTemplate> WrapperTemplate();
  // The constructor function of a resource type whose methods are on its
  // prototype (0308), made once in the context: the instances it makes carry
  // the internal field of a wrapper, and `new T()` throws.
  v8::MaybeLocal<v8::Function> ConstructorOf(v8::Local<v8::Context> context,
                                             const void* type_id);
  // The second pass of the weak callback of a wrapper, the one that may touch
  // the plugin.
  static void OnWrapperCollected(const v8::WeakCallbackInfo<HandleSlot>& info);

  v8::Isolate* const isolate_;
  v8::ExternalMemoryAccounter memory_;
  // The callback of the methods of a resource type, as the context installs it.
  v8::FunctionCallback method_callback_ = nullptr;
  // The slots of the context, by address, and the borrows of the call under
  // way. A slot owns its memory: the callback of its wrapper takes it.
  std::vector<HandleSlot*> slot_li_;
  std::vector<CallBorrow> borrow_li_;
  // The values the plugin keeps. The deque keeps the address of an entry, which
  // a weak global of V8 holds.
  std::deque<GlobalSlot> global_li_;
  std::vector<size_t> free_li_;
  std::map<uint32_t, v8::Global<v8::Private>> private_li_;
  v8::Global<v8::ObjectTemplate> wrapper_template_;
  // The constructor of each resource type with methods, by the type it makes.
  std::map<const void*, v8::Global<v8::Function>> ctor_li_;
  bool closed_ = false;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_HANDLE_H_
