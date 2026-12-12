#ifndef WEB0_PLUGIN_WINDOW_SHAPE_H_
#define WEB0_PLUGIN_WINDOW_SHAPE_H_

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "web0/include/web0_plugin.h"

// The one table of the shape of a window: the switches a page writes, the
// bits of the ABI, and the capability of the platform each one asks for
// (1301, 1303). The presets of `open` and the status of a shape read it too.
namespace web0 {

struct ShapeKey {
  // The name the JavaScript side writes.
  const char* name;
  uint32_t bit;
  // The capability of the platform the bit asks for, 0 for one every
  // platform makes.
  uint32_t cap;
};

// The shape bits, in the order the JavaScript object names them. The
// decoration has two spellings, and `decorated` comes after `frameless`: the
// one written last wins.
inline constexpr ShapeKey kShapeKeyLi[] = {
    {"frameless", WEB0_PL_SHAPE_FRAMELESS, WEB0_PL_WINCAP_FRAMELESS},
    {"transparent", WEB0_PL_SHAPE_TRANSPARENT, WEB0_PL_WINCAP_TRANSPARENT},
    {"on_top", WEB0_PL_SHAPE_ON_TOP, WEB0_PL_WINCAP_ON_TOP},
    {"fullscreen", WEB0_PL_SHAPE_FULLSCREEN, 0},
    {"resizable", WEB0_PL_SHAPE_RESIZABLE, 0},
    {"decorated", WEB0_PL_SHAPE_DECORATED, WEB0_PL_WINCAP_FRAMELESS},
    {"accept_events", WEB0_PL_SHAPE_ACCEPT_EVENTS, WEB0_PL_WINCAP_IGNORE_MOUSE},
    {"forward_mouse", WEB0_PL_SHAPE_FORWARD_MOUSE,
     WEB0_PL_WINCAP_FORWARD_MOUSE},
    {"focusable", WEB0_PL_SHAPE_FOCUSABLE, 0},
};

inline base::span<const ShapeKey> ShapeKeyLi() {
  return kShapeKeyLi;
}

// Every shape bit this ABI names.
inline constexpr uint32_t ShapeAll() {
  uint32_t bits = 0;
  for (const ShapeKey& key : kShapeKeyLi) {
    bits |= key.bit;
  }
  return bits;
}
inline constexpr uint32_t kShapeAll = ShapeAll();
static_assert(kShapeAll == (WEB0_PL_SHAPE_FOCUSABLE | (WEB0_PL_SHAPE_FOCUSABLE - 1)),
              "the shape bits of the ABI are not the ones of the table");

// The switch an object writes, by the name of the JavaScript side.
inline const ShapeKey* ShapeKeyOfName(std::string_view name) {
  for (const ShapeKey& key : kShapeKeyLi) {
    if (name == key.name) {
      return &key;
    }
  }
  return nullptr;
}

// Whether every shape bit `shape` and `shape_have` name is one of this ABI:
// false for a bit it does not name, which is ERR_ARG and never a quiet drop.
inline constexpr bool ShapeBitsKnown(uint32_t shape, uint32_t shape_have) {
  return ((shape | shape_have) & ~kShapeAll) == 0;
}

// The decoration has two spellings, and both at once that disagree are no
// ask: the caller wrote a shape it did not mean (1303).
inline constexpr bool ShapeDecorationContradicts(uint32_t shape,
                                                 uint32_t shape_have) {
  constexpr uint32_t kDecoration =
      WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_DECORATED;
  return (shape_have & kDecoration) == kDecoration &&
         ((shape & WEB0_PL_SHAPE_FRAMELESS) != 0) ==
             ((shape & WEB0_PL_SHAPE_DECORATED) != 0);
}

// The status of a shape of a window of `cap_bits` (the bits of
// WEB0_PL_WINCAP_*): OK, ERR_ARG for a bit the ABI does not name, or
// ERR_UNSUPPORTED for one the platform cannot make. `runtime` also needs the
// platform to change the shape of a window that is already there.
inline web0_pl_status_t ShapeBitsStatus(uint32_t cap_bits,
                                        uint32_t shape,
                                        uint32_t shape_have,
                                        bool runtime) {
  if (!ShapeBitsKnown(shape, shape_have)) {
    return WEB0_PL_ERR_ARG;
  }
  if (shape_have == 0) {
    return WEB0_PL_OK;
  }
  if (runtime && (cap_bits & WEB0_PL_WINCAP_LIVE_SHAPE) == 0) {
    return WEB0_PL_ERR_UNSUPPORTED;
  }
  for (const ShapeKey& key : kShapeKeyLi) {
    if ((shape_have & key.bit) != 0 && key.cap != 0 &&
        (cap_bits & key.cap) == 0) {
      return WEB0_PL_ERR_UNSUPPORTED;
    }
  }
  return WEB0_PL_OK;
}

// The presets of `open` (1303), by the value of WEB0_PL_MODE_*: the bits a
// preset asks for, and whether it also leaves the task bar.
struct WindowMode {
  uint32_t shape;
  bool skip_taskbar;
};

inline constexpr WindowMode kWindowModeLi[] = {
    /* WEB0_PL_MODE_NORMAL */ {0, false},
    /* WEB0_PL_MODE_FRAMELESS */ {WEB0_PL_SHAPE_FRAMELESS, false},
    /* WEB0_PL_MODE_TRANSPARENT */
    {WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT, false},
    /* WEB0_PL_MODE_TOOL */
    {WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_ON_TOP, true},
    /* WEB0_PL_MODE_PET */
    {WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT |
         WEB0_PL_SHAPE_ON_TOP,
     true},
    /* WEB0_PL_MODE_FULLSCREEN */ {WEB0_PL_SHAPE_FULLSCREEN, false},
};
static_assert(std::size(kWindowModeLi) == WEB0_PL_MODE_FULLSCREEN + 1,
              "the presets of the ABI are not the ones of the table");

// The bits the preset `mode` names. The caller writes its switches over them
// in `shape` and `shape_have`; a mode the ABI does not name is ERR_ARG.
inline web0_pl_status_t ExpandWindowMode(int32_t mode,
                                         uint32_t* shape,
                                         uint32_t* shape_have,
                                         bool* skip_taskbar) {
  if (mode < 0 || static_cast<size_t>(mode) >= std::size(kWindowModeLi)) {
    return WEB0_PL_ERR_ARG;
  }
  const WindowMode& preset = UNSAFE_BUFFERS(kWindowModeLi[mode]);
  *shape = preset.shape;
  *shape_have = preset.shape;
  *skip_taskbar = preset.skip_taskbar;
  return WEB0_PL_OK;
}

// The status of a shape of a window that wants to be out of the task bar:
// ERR_UNSUPPORTED where the platform has no task bar to stay out of (1304
// gives the platforms that can).
inline web0_pl_status_t SkipTaskbarStatus(uint32_t cap_bits,
                                          bool skip_taskbar) {
  if (!skip_taskbar || (cap_bits & WEB0_PL_WINCAP_SKIP_TASKBAR) != 0) {
    return WEB0_PL_OK;
  }
  return WEB0_PL_ERR_UNSUPPORTED;
}

// The options of a window with the switches of `shape` written over them: a
// bit of `shape_have` applies, and the decoration has two spellings, the one
// written last wins (1303). The options are the ones of the client, which
// completes the type where it calls this.
template <typename Options>
Options ShapeOf(uint32_t shape, uint32_t shape_have, Options opt) {
  for (const ShapeKey& key : kShapeKeyLi) {
    if ((shape_have & key.bit) == 0) {
      continue;
    }
    const bool on = (shape & key.bit) != 0;
    switch (key.bit) {
      case WEB0_PL_SHAPE_FRAMELESS:
        opt.frameless = on;
        break;
      case WEB0_PL_SHAPE_DECORATED:
        opt.frameless = !on;
        break;
      case WEB0_PL_SHAPE_TRANSPARENT:
        opt.transparent = on;
        break;
      case WEB0_PL_SHAPE_ON_TOP:
        opt.on_top = on;
        break;
      case WEB0_PL_SHAPE_FULLSCREEN:
        opt.fullscreen = on;
        break;
      case WEB0_PL_SHAPE_RESIZABLE:
        opt.resizable = on;
        break;
      case WEB0_PL_SHAPE_ACCEPT_EVENTS:
        opt.accept_events = on;
        break;
      case WEB0_PL_SHAPE_FORWARD_MOUSE:
        opt.forward_mouse = on;
        break;
      case WEB0_PL_SHAPE_FOCUSABLE:
        opt.focusable = on;
        break;
      default:
        break;
    }
  }
  return opt;
}

}  // namespace web0

#endif  // WEB0_PLUGIN_WINDOW_SHAPE_H_
