#ifndef WEB0_PLUGIN_PLUGIN_ENV_H_
#define WEB0_PLUGIN_PLUGIN_ENV_H_

#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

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

}  // namespace web0

#endif  // WEB0_PLUGIN_PLUGIN_ENV_H_
