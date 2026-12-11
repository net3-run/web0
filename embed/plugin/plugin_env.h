#ifndef WEB0_PLUGIN_PLUGIN_ENV_H_
#define WEB0_PLUGIN_PLUGIN_ENV_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "v8/include/v8-local-handle.h"
#include "v8/include/v8-maybe.h"
#include "v8/include/v8-primitive.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

struct PluginFunction;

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
