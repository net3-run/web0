#include "web0/plugin/plugin_context.h"

#include <string_view>

#include "v8/include/v8-container.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "web0/platform/native_window.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/id.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_shape.h"

namespace web0 {

// The private slots of a window handle: JS cannot read or write them, and
// the names are the keys of the process-wide table of the private names.
constexpr std::string_view kWinIdSlot = "web0:window:id";
constexpr std::string_view kWinGenerationSlot = "web0:window:generation";

v8::Local<v8::Value> BuiltinWindowHandle(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        int64_t window_id,
                                        uint32_t generation) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  v8::Local<v8::Private> id_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinIdSlot));
  object->SetPrivate(context, id_key,
                     v8::Number::New(isolate, static_cast<double>(window_id)))
      .Check();
  v8::Local<v8::Private> generation_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinGenerationSlot));
  object->SetPrivate(context, generation_key,
                     v8::Number::New(isolate, generation))
      .Check();
  return object;
}

// The window a handle names: the id of the private slot of the handle. 0
// where the value is no handle: a bare number and an object of another shape
// name no window (1303).
int64_t BuiltinWindowIdOf(v8::Local<v8::Context> context,
                          v8::Local<v8::Value> value) {
  if (!value->IsObject()) {
    return 0;
  }
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Private> id_key =
      v8::Private::ForApi(isolate, StringOf(isolate, kWinIdSlot));
  v8::Local<v8::Value> id;
  if (!value.As<v8::Object>()->GetPrivate(context, id_key).ToLocal(&id) ||
      !id->IsNumber()) {
    return 0;
  }
  int64_t number = 0;
  return id->IntegerValue(context).To(&number) ? number : 0;
}

v8::Local<v8::Value> BuiltinPlatformCap(v8::Isolate* isolate,
                                      v8::Local<v8::Context> context,
                                      uint32_t bits) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  for (const PlatformCap& cap : PlatformCapLi()) {
    object->Set(context, StringOf(isolate, cap.name),
                v8::Boolean::New(isolate, (bits & cap.bit) != 0))
        .Check();
  }
  object->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return object;
}

// The shape bits `shapeSet` names: every key written is a bit of the shape,
// and a bit of `shape_have`, so a switch left out stays what it was.
// `skip_taskbar` is no shape bit of the ABI: it is a switch of `open` alone,
// and the shape of a window that is already there does not carry it (1303).
bool BuiltinShapeOf(v8::Isolate* isolate,
             v8::Local<v8::Context> context,
             v8::Local<v8::Value> value,
             uint32_t* shape,
             uint32_t* shape_have) {
  if (!value->IsObject()) {
    return false;
  }
  v8::Local<v8::Object> object = value.As<v8::Object>();
  *shape = 0;
  *shape_have = 0;
  for (const ShapeKey& key : ShapeKeyLi()) {
    v8::Local<v8::Value> flag;
    if (!object->Get(context, StringOf(isolate, key.name)).ToLocal(&flag)) {
      return false;
    }
    if (flag->IsUndefined() || flag->IsNull()) {
      continue;
    }
    if (!flag->IsBoolean()) {
      return false;
    }
    *shape_have |= key.bit;
    if (flag->BooleanValue(isolate)) {
      *shape |= key.bit;
    }
  }
  return !ShapeDecorationContradicts(*shape, *shape_have);
}


// The rectangle a result carries, as the object `bounds` answers with.
v8::Local<v8::Object> BuiltinRectValue(v8::Isolate* isolate,
                                       v8::Local<v8::Context> context,
                                       const web0_pl_rect_t& rect) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  object->Set(context, StringOf(isolate, "x"),
              v8::Number::New(isolate, rect.x)).Check();
  object->Set(context, StringOf(isolate, "y"),
              v8::Number::New(isolate, rect.y)).Check();
  object->Set(context, StringOf(isolate, "width"),
              v8::Number::New(isolate, rect.width)).Check();
  object->Set(context, StringOf(isolate, "height"),
              v8::Number::New(isolate, rect.height)).Check();
  return object;
}

// The answer of the `prevent` of a close callback: the ask of the close is
// prevented, and the window stays (1303). The data of the function is the id
// of the ask, as a word: a callback that keeps the function past the life of
// its subscription names an ask the service has decided already, which hears
// nothing. The pages and the startup script share it (1303).
void BuiltinPreventClose(const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t number = reinterpret_cast<uint64_t>(
      info.Data().As<v8::External>()->Value(v8::kExternalPointerTypeTagDefault));
  if (number != 0) {
    HostService::Get().PreventClose(IdOf(IdKind::kAsk, number));
  }
}

// The window id at `at`, where the call names one; 0 where it does not.
int64_t BuiltinWindowIdArg(v8::Local<v8::Context> context,
                           const v8::FunctionCallbackInfo<v8::Value>& info,
                           int at) {
  return at < info.Length() ? BuiltinWindowIdOf(context, info[at]) : 0;
}

bool BuiltinIntArg(v8::Local<v8::Context> context,
                   const v8::FunctionCallbackInfo<v8::Value>& info,
                   int at,
                   int32_t* out) {
  return at < info.Length() && info[at]->Int32Value(context).To(out);
}

// The kinds of events an `on` names: the mask of the ABI, or the names of the
// kinds in an array. The pages and the startup script share it (1303).
bool BuiltinEventMaskOf(v8::Isolate* isolate,
                        v8::Local<v8::Context> context,
                        v8::Local<v8::Value> value,
                        uint32_t* mask) {
  if (value->IsNumber()) {
    int32_t number = 0;
    if (!value->Int32Value(context).To(&number)) {
      return false;
    }
    *mask = static_cast<uint32_t>(number);
    return true;
  }
  if (!value->IsArray()) {
    return false;
  }
  v8::Local<v8::Array> name_li = value.As<v8::Array>();
  uint32_t bits = 0;
  for (uint32_t at = 0; at < name_li->Length(); ++at) {
    v8::Local<v8::Value> name;
    if (!name_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
      return false;
    }
    v8::String::Utf8Value text(isolate, name);
    if (!*text) {
      return false;
    }
    const std::string_view name_text(*text, text.length());
    const uint32_t bit = EventMaskOfName(name_text);
    if (bit == 0) {
      return false;
    }
    bits |= bit;
  }
  *mask = bits;
  return true;
}

// The object of one event of a window, as the page and the startup script
// read it (1303): the kind, the window, the snapshot of the state, and, for
// a close ask, the function that prevents it as the second argument. Answers
// how many arguments the callback takes.
int BuiltinEventArgs(v8::Isolate* isolate,
                     v8::Local<v8::Context> context,
                     const HostEvent& event,
                     v8::Local<v8::Value> (&arg_li)[2]) {
  v8::Local<v8::Object> object = v8::Object::New(isolate);
  object
      ->Set(context, StringOf(isolate, "kind"),
            v8::Number::New(isolate, event.kind))
      .Check();
  object
      ->Set(context, StringOf(isolate, "id"),
            v8::Number::New(isolate, static_cast<double>(event.window_id)))
      .Check();
  object
      ->Set(context, StringOf(isolate, "generation"),
            v8::Number::New(isolate, event.generation))
      .Check();
  object
      ->Set(context, StringOf(isolate, "bounds"),
            BuiltinRectValue(isolate, context,
                             web0_pl_rect_t{event.state.bounds.x,
                                            event.state.bounds.y,
                                            event.state.bounds.width,
                                            event.state.bounds.height}))
      .Check();
  object->Set(context, StringOf(isolate, "show"),
              v8::Number::New(isolate, event.state.show))
      .Check();
  object->Set(context, StringOf(isolate, "on_top"),
              v8::Boolean::New(isolate, event.state.on_top != 0))
      .Check();
  object->Set(context, StringOf(isolate, "focused"),
              v8::Boolean::New(isolate, event.state.focused != 0))
      .Check();
  arg_li[0] = object;
  arg_li[1] = v8::Undefined(isolate);
  if (event.request == 0) {
    return 1;
  }
  v8::Local<v8::Function> prevent;
  if (!v8::Function::New(
           context, &BuiltinPreventClose,
           v8::External::New(isolate,
                             reinterpret_cast<void*>(IdNumber(event.request)),
                             v8::kExternalPointerTypeTagDefault))
           .ToLocal(&prevent)) {
    return 1;
  }
  arg_li[1] = prevent;
  return 2;
}

}  // namespace web0
