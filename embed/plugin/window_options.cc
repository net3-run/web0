#include "web0/plugin/window_options.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_shape.h"

namespace web0 {

namespace {

// `object[name]`, or false where its getter threw.
bool FieldOf(v8::Isolate* isolate,
             v8::Local<v8::Context> context,
             v8::Local<v8::Object> object,
             const char* name,
             v8::Local<v8::Value>* out) {
  return object->Get(context, StringOf(isolate, name)).ToLocal(out);
}

// The int32 `object[name]`, where it is written: `have` says so, and a value
// that is no int32 answers false. A field left out keeps `out` and leaves
// `have` false.
bool IntFieldOf(v8::Isolate* isolate,
                v8::Local<v8::Context> context,
                v8::Local<v8::Object> object,
                const char* name,
                int32_t* out,
                bool* have) {
  v8::Local<v8::Value> value;
  if (!FieldOf(isolate, context, object, name, &value)) {
    return false;
  }
  *have = !value->IsUndefined() && !value->IsNull();
  if (!*have) {
    return true;
  }
  if (!value->IsInt32()) {
    return false;
  }
  *out = value->Int32Value(context).FromJust();
  return true;
}

// The boolean `object[name]`, where it is written.
bool BoolFieldOf(v8::Isolate* isolate,
                 v8::Local<v8::Context> context,
                 v8::Local<v8::Object> object,
                 const char* name,
                 bool* out,
                 bool* have) {
  v8::Local<v8::Value> value;
  if (!FieldOf(isolate, context, object, name, &value)) {
    return false;
  }
  *have = !value->IsUndefined() && !value->IsNull();
  if (!*have) {
    return true;
  }
  if (!value->IsBoolean()) {
    return false;
  }
  *out = value->BooleanValue(isolate);
  return true;
}

// The text `object[name]`, where it is written.
bool TextFieldOf(v8::Isolate* isolate,
                 v8::Local<v8::Context> context,
                 v8::Local<v8::Object> object,
                 const char* name,
                 std::string* out,
                 bool* have) {
  v8::Local<v8::Value> value;
  if (!FieldOf(isolate, context, object, name, &value)) {
    return false;
  }
  *have = !value->IsUndefined() && !value->IsNull();
  if (!*have) {
    return true;
  }
  if (!value->IsString()) {
    return false;
  }
  *out = TextOf(isolate, value);
  return true;
}

// The capabilities of `cap_li`: a field left out keeps `cap`, and a list the
// vocabulary cannot name is refused (1602).
bool CapLiOf(v8::Isolate* isolate,
             v8::Local<v8::Context> context,
             v8::Local<v8::Object> object,
             CapSet* cap,
             std::string* error) {
  v8::Local<v8::Value> value;
  if (!FieldOf(isolate, context, object, "cap_li", &value)) {
    return false;
  }
  if (value->IsUndefined() || value->IsNull()) {
    return true;
  }
  if (!value->IsArray()) {
    *error = "cap_li is an array of capability names";
    return false;
  }
  v8::Local<v8::Array> name_li = value.As<v8::Array>();
  std::vector<std::string> text_li;
  text_li.reserve(name_li->Length());
  for (uint32_t at = 0; at < name_li->Length(); ++at) {
    v8::Local<v8::Value> name;
    if (!name_li->Get(context, at).ToLocal(&name)) {
      return false;
    }
    if (!name->IsString()) {
      *error = "cap_li is an array of capability names";
      return false;
    }
    text_li.push_back(TextOf(isolate, name));
  }
  return ParseCapLi(text_li, cap, error);
}

}  // namespace

bool ReadWindowOp(v8::Isolate* isolate,
                  v8::Local<v8::Context> context,
                  v8::Local<v8::Value> options,
                  const WindowOp* seed,
                  WindowOp* out,
                  std::string* error) {
  if (!options->IsObject()) {
    *error = "open takes an object";
    return false;
  }
  v8::Local<v8::Object> object = options.As<v8::Object>();
  WindowOp op = *seed;
  // A url left out keeps the one of the seed: `open` refuses an empty one,
  // and the UI thread gives a `new_window` answer the url of the request.
  bool url_have = false;
  if (!TextFieldOf(isolate, context, object, "url", &op.url, &url_have)) {
    *error = "url is a string";
    return false;
  }
  op.url_have = url_have;
  // A side of 0 keeps the default of the client: the UI thread reads the
  // sides that are there (1303).
  int32_t width = 0;
  int32_t height = 0;
  bool width_have = false;
  bool height_have = false;
  if (!IntFieldOf(isolate, context, object, "width", &width, &width_have) ||
      !IntFieldOf(isolate, context, object, "height", &height, &height_have)) {
    *error = "width and height are integers";
    return false;
  }
  if (width_have) {
    op.bounds.width = width;
  }
  if (height_have) {
    op.bounds.height = height;
  }
  // The least and the most content size, where the caller named them. A side
  // of 0 keeps the default, and a side of 0 of the most size is the limit of
  // the platform (1303).
  if (!IntFieldOf(isolate, context, object, "min_width", &op.limit.x,
                  &width_have) ||
      !IntFieldOf(isolate, context, object, "min_height", &op.limit.y,
                  &height_have) ||
      !IntFieldOf(isolate, context, object, "max_width", &op.limit.width,
                  &width_have) ||
      !IntFieldOf(isolate, context, object, "max_height", &op.limit.height,
                  &height_have)) {
    *error = "the sizes of a window are integers";
    return false;
  }
  // The content origin, where the caller wrote both sides: a window without
  // one centers itself.
  int32_t x = 0;
  int32_t y = 0;
  bool x_have = false;
  bool y_have = false;
  if (!IntFieldOf(isolate, context, object, "x", &x, &x_have) ||
      !IntFieldOf(isolate, context, object, "y", &y, &y_have)) {
    *error = "x and y are integers";
    return false;
  }
  if (x_have || y_have) {
    if (!x_have || !y_have) {
      *error = "x and y are integers";
      return false;
    }
    op.origin = HostRect{x, y, 0, 0};
    op.origin_have = true;
    op.center = false;
  }
  // The color under the page, and the show of the window itself after
  // `ready` (1303).
  int32_t background = 0;
  bool background_have = false;
  if (!IntFieldOf(isolate, context, object, "background", &background,
                  &background_have)) {
    *error = "background is an integer of 0xRRGGBBAA";
    return false;
  }
  if (background_have) {
    op.background = static_cast<uint32_t>(background);
    op.background_have = true;
  }
  bool show = true;
  bool show_have = false;
  if (!BoolFieldOf(isolate, context, object, "show", &show, &show_have)) {
    *error = "show is a boolean";
    return false;
  }
  if (show_have) {
    op.show = show;
  }
  // The text of the title bar until the page has one of its own.
  bool title_have = false;
  if (!TextFieldOf(isolate, context, object, "title", &op.window_title,
                   &title_have)) {
    *error = "title is a string";
    return false;
  }
  // The window the new one belongs above, as the handle of a window names it.
  v8::Local<v8::Value> parent;
  if (!FieldOf(isolate, context, object, "parent", &parent)) {
    return false;
  }
  if (!parent->IsUndefined() && !parent->IsNull()) {
    op.parent = BuiltinWindowIdOf(context, parent);
  }
  // The kind of the window and where its navigation may go, as the numbers
  // of the ABI: a text of the versions before the constants is no option.
  int32_t trust = op.trust;
  bool trust_have = false;
  if (!IntFieldOf(isolate, context, object, "trust", &trust, &trust_have)) {
    *error = "trust is a number the module names";
    return false;
  }
  if (trust_have) {
    if (trust != WEB0_PL_TRUST_APP && trust != WEB0_PL_TRUST_WEB) {
      *error = "trust is TRUST_APP or TRUST_WEB";
      return false;
    }
    op.trust = trust;
  }
  int32_t nav = op.nav;
  bool nav_have = false;
  if (!IntFieldOf(isolate, context, object, "nav", &nav, &nav_have)) {
    *error = "nav is a number the module names";
    return false;
  }
  if (nav_have) {
    if (nav != WEB0_PL_NAV_EXTERNAL && nav != WEB0_PL_NAV_DENY &&
        nav != WEB0_PL_NAV_ALLOW) {
      *error = "nav is NAV_EXTERNAL, NAV_DENY or NAV_ALLOW";
      return false;
    }
    op.nav = nav;
  }
  int32_t mode = op.mode;
  bool mode_have = false;
  if (!IntFieldOf(isolate, context, object, "mode", &mode, &mode_have)) {
    *error = "mode is a number the module names";
    return false;
  }
  if (mode_have) {
    if (mode < WEB0_PL_MODE_NORMAL || mode > WEB0_PL_MODE_FULLSCREEN) {
      *error = "mode is a preset of the module";
      return false;
    }
    op.mode = mode;
  }
  // The switches of the shape, as a page writes them (1303).
  if (!BuiltinShapeOf(isolate, context, object, &op.shape, &op.shape_have)) {
    *error = "a window switch is a boolean";
    return false;
  }
  // A page hands a window what the page holds; the startup script grants a
  // set of its own, and a `new_window` answer grants one too (1602, 1604).
  if (op.caller_is_host) {
    if (!CapLiOf(isolate, context, object, &op.cap, error)) {
      return false;
    }
  } else {
    op.cap = AppPageCap() & op.caller_cap;
  }
  *out = std::move(op);
  return true;
}

}  // namespace web0
