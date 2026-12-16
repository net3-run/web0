#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "web0/client/config.h"
#include "web0/client/host/runtime.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/id.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"
#include "web0/platform/app_dir.h"

namespace web0::host {

namespace {

// The words the call sites of the runtime share.
constexpr char kScriptGone[] = "the startup script is gone";
constexpr char kNoSuchExport[] = "the module of the client has no such export";

}  // namespace

v8::Local<v8::Array> Runtime::MakeArgLi(v8::Local<v8::Context> context) {
  v8::Local<v8::Array> array = v8::Array::New(isolate_, arg_li_.size());
  for (size_t at = 0; at < arg_li_.size(); ++at) {
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate_, arg_li_[at].data(),
                                 v8::NewStringType::kNormal,
                                 arg_li_[at].size())
             .ToLocal(&text)) {
      return array;
    }
    array->Set(context, static_cast<uint32_t>(at), text).Check();
  }
  array->SetIntegrityLevel(context, v8::IntegrityLevel::kFrozen).Check();
  return array;
}

v8::MaybeLocal<v8::Value> Runtime::AppExportOf(
    std::string_view name,
    v8::Local<v8::Context> context) {
  // The exports of `web0:app` the host answers (1603): a call of the
  // application, the frozen list of the arguments, or a constant of the
  // client. The window module and the plugins never come through here.
  enum class Value { kNone, kArgLi, kAppDir, kExeDir, kVersion, kDirKind };
  struct Entry {
    std::string_view name;
    v8::FunctionCallback fn;
    Value value;
    // The kind a constant of the directories carries: the entry names the
    // number it exports, from the one vocabulary the kinds have (2006).
    AppDirKind kind = AppDirKind::kData;
  };
  static constexpr Entry kEntryLi[] = {
      {"name", &Runtime::AppName, Value::kNone},
      {"loadPlugin", &Runtime::AppLoadPlugin, Value::kNone},
      // The lifecycle of the application (1604): keep-alive, exit and the app
      // events, the main script alone.
      {"allow", &Runtime::AppAllow, Value::kNone},
      {"keepAlive", &Runtime::AppKeepAlive, Value::kNone},
      {"exit", &Runtime::AppExit, Value::kNone},
      {"on", &Runtime::AppOn, Value::kNone},
      {"off", &Runtime::AppOff, Value::kNone},
      // The directories of the OS application (2006): the call of the main
      // script, and the kinds it names.
      {"dir", &Runtime::AppDirOf, Value::kNone},
      {"DATA", nullptr, Value::kDirKind, AppDirKind::kData},
      {"CACHE", nullptr, Value::kDirKind, AppDirKind::kCache},
      {"CONFIG", nullptr, Value::kDirKind, AppDirKind::kConfig},
      {"TEMP", nullptr, Value::kDirKind, AppDirKind::kTemp},
      {"arg_li", nullptr, Value::kArgLi},
      {"app_dir", nullptr, Value::kAppDir},
      {"exe_dir", nullptr, Value::kExeDir},
      {"version", nullptr, Value::kVersion},
  };
  for (const Entry& entry : kEntryLi) {
    if (entry.name != name) {
      continue;
    }
    if (entry.fn) {
      return MakeFunction(context, entry.fn);
    }
    switch (entry.value) {
      case Value::kArgLi:
        return MakeArgLi(context);
      case Value::kAppDir:
        return StringOf(isolate_, AppDir());
      case Value::kExeDir:
        return StringOf(isolate_, ExeDir());
      case Value::kVersion:
        return StringOf(isolate_, ClientVersion());
      case Value::kDirKind:
        // The number of the kind of the entry itself: the name and the
        // value align at compile time, with no second table to read (2006).
        return v8::Number::New(
            isolate_, static_cast<double>(static_cast<int32_t>(entry.kind)));
      case Value::kNone:
        break;
    }
  }
  ThrowError(isolate_, kNoSuchExport);
  return v8::MaybeLocal<v8::Value>();
}

Runtime::PluginState Runtime::PluginStateOf(std::string_view name) const {
  // A load on its way makes every plugin module wait: the table it appends to
  // is the one a bind would read (1609).
  if (!plugin_wait_li_.empty()) {
    return PluginState::kLoading;
  }
  return plugin_allow_li_.contains(name) ? PluginState::kLoaded
                                         : PluginState::kNone;
}

// static
void* Runtime::AskData(uint64_t request) {
  return reinterpret_cast<void*>(static_cast<uintptr_t>(IdNumber(request)));
}

// static
uint64_t Runtime::AskOf(v8::Local<v8::Data> data) {
  return IdOf(IdKind::kAsk,
              reinterpret_cast<uintptr_t>(
                  data.As<v8::External>()->Value(
                      v8::kExternalPointerTypeTagDefault)));
}

// static
void Runtime::AppName(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsString()) {
    ThrowType(isolate, "name takes a string");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, isolate->GetCurrentContext(), "StateError",
               "the first window is there");
    return;
  }
  const std::string name = TextOf(isolate, info[0]);
  SetClientName(name);
  self->services_.update_name.Run(name);
}

// static
void Runtime::AppLoadPlugin(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 1 || !info[0]->IsArray()) {
    ThrowType(isolate, "loadPlugin takes an array of names");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, context, "StateError",
               "the first window is there");
    return;
  }
  // The table of the plugins does not move once a module bound a function of
  // it (1609): a load now would leave the functions that are there naming a
  // table that moved.
  if (self->plugin_context_->has_bound_module()) {
    ThrowNamed(isolate, context, "StateError",
               "a plugin module is imported already");
    return;
  }
  v8::Local<v8::Array> ask = info[0].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      ThrowType(isolate, "a plugin name is a string");
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return;
  }
  v8::Local<v8::Promise> promise = resolver->GetPromise();
  // The load is one call of the script, with a word of its own: no table of the
  // process hands it out.
  const uint64_t load_id = AllocId(IdKind::kCall);
  self->plugin_li_.emplace(load_id, v8::Global<v8::Object>(isolate, resolver));
  // No module of these names is importable until the load came back: a table
  // that is still growing is no table to bind (1609).
  for (const std::string& name : name_li) {
    ++self->plugin_wait_li_[name];
  }
  std::vector<std::string> wait_li = name_li;
  self->services_.load_plugin.Run(
      name_li,
      base::BindPostTask(
          base::SingleThreadTaskRunner::GetCurrentDefault(),
          base::BindOnce(&Runtime::PluginsLoaded, base::Unretained(self),
                         load_id, std::move(wait_li))));
  info.GetReturnValue().Set(promise);
}

// static
void Runtime::AppAllow(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[0]->IsString() || !info[1]->IsArray()) {
    ThrowType(isolate, "allow takes an origin and an array of names");
    return;
  }
  if (HasWindow()) {
    ThrowNamed(isolate, context, "StateError",
               "the first window is there");
    return;
  }
  const std::string origin = TextOf(isolate, info[0]);
  v8::Local<v8::Array> ask = info[1].As<v8::Array>();
  std::vector<std::string> name_li;
  name_li.reserve(ask->Length());
  for (uint32_t at = 0; at < ask->Length(); ++at) {
    v8::Local<v8::Value> value;
    if (!ask->Get(context, at).ToLocal(&value) || !value->IsString()) {
      ThrowType(isolate, "a name of allow is a string");
      return;
    }
    name_li.push_back(TextOf(isolate, value));
  }
  std::string error;
  if (!AddPolicyRule(origin, name_li, &error)) {
    ThrowError(isolate, error);
  }
}

// static
void Runtime::AppDirOf(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  // The kind is one of the numbers the module exports as `DATA`, `CACHE`,
  // `CONFIG` and `TEMP` (2006): a number of the script, never a string.
  if (info.Length() < 1 || !info[0]->IsInt32()) {
    ThrowType(isolate, "dir takes a kind of the app directories");
    return;
  }
  const BuiltinConstant* kind =
      FindAppDirKind(info[0]
                         ->Int32Value(isolate->GetCurrentContext())
                         .FromMaybe(0));
  if (!kind) {
    ThrowType(isolate, "dir takes one of DATA, CACHE, CONFIG, TEMP");
    return;
  }
  // The platform names the domain. One with no domain for the kind yet
  // answers nothing: the script hears `Unsupported`, never an empty path
  // (2006).
  std::string dir;
  if (!OsDirOf(static_cast<AppDirKind>(kind->value), ClientName(), &dir)) {
    ThrowNamed(isolate, isolate->GetCurrentContext(), "Unsupported",
               "the platform has no such directory");
    return;
  }
  info.GetReturnValue().Set(StringOf(isolate, dir));
}

// static
void Runtime::AppKeepAlive(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() < 1 || !info[0]->IsBoolean()) {
    ThrowType(isolate, "keepAlive takes a boolean");
    return;
  }
  const bool on = info[0]->BooleanValue(isolate);
  if (self->terminate_requested_.load() || !self->services_.keep_alive) {
    return;
  }
  // The keep-alive lives on the UI thread: a source is one call there,
  // whatever the windows are (1604).
  self->services_.keep_alive.Run(on);
}

// static
void Runtime::AppExit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  int32_t code = 0;
  if (info.Length() > 0 && !info[0]->Int32Value(context).To(&code)) {
    // `valueOf` threw: the exception is the answer.
    return;
  }
  if (self->terminate_requested_.load() || !self->services_.exit_app) {
    return;
  }
  // The exit skips `before_quit`, and the code is the one the script gave
  // (1604).
  self->services_.exit_app.Run(code);
}

// static
void Runtime::AppOn(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  if (info.Length() < 2 || !info[1]->IsFunction()) {
    ThrowType(isolate, "on takes the names of the events and a function");
    return;
  }
  // One name, or an array of them, as the `on` of `web0:window` takes the
  // kinds (1303). The vocabulary is closed: an unknown name is a TypeError,
  // never a subscription to nothing (1604).
  uint32_t mask = 0;
  bool names_ok = info[0]->IsString();
  if (names_ok) {
    const std::optional<AppEventKind> kind =
        AppEventOfName(TextOf(isolate, info[0]));
    if (!kind) {
      names_ok = false;
    } else {
      mask = AppEventBit(*kind);
    }
  } else if (info[0]->IsArray()) {
    names_ok = true;
    v8::Local<v8::Array> name_li = info[0].As<v8::Array>();
    for (uint32_t at = 0; at < name_li->Length() && names_ok; ++at) {
      v8::Local<v8::Value> name;
      if (!name_li->Get(context, at).ToLocal(&name) || !name->IsString()) {
        names_ok = false;
        break;
      }
      const std::optional<AppEventKind> kind =
          AppEventOfName(TextOf(isolate, name));
      if (!kind) {
        names_ok = false;
        break;
      }
      mask |= AppEventBit(*kind);
    }
  }
  if (!names_ok) {
    ThrowType(isolate, "on takes the names of the app events and a function");
    return;
  }
  // An empty list names no event: the subscription would watch nothing, and
  // the script would hear of it as a hub that is gone (1604).
  if (mask == 0) {
    ThrowType(isolate, "on takes at least one app event");
    return;
  }
  auto* event = new HostAppEvent();
  event->fn.Reset(isolate, info[1].As<v8::Function>());
  AppEventCallback callback;
  callback.data = event;
  callback.call = &Runtime::HostAppEventMarker;
  callback.drop = &Runtime::DropHostAppEvent;
  const uint64_t subscription = AppEvents::Get().Subscribe(mask, callback);
  if (subscription == 0) {
    event->fn.Reset();
    delete event;
    ThrowError(isolate, kScriptGone);
    return;
  }
  info.GetReturnValue().Set(
      v8::Number::New(isolate, static_cast<double>(IdNumber(subscription))));
}

// static
void Runtime::AppOff(const v8::FunctionCallbackInfo<v8::Value>& info) {
  Runtime* self = Self(info);
  if (!self) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  uint64_t subscription = 0;
  if (info.Length() < 1 ||
      !web0::SafeSubscriptionId(isolate, info[0], &subscription)) {
    return;
  }
  AppEvents::Get().Unsubscribe(IdOf(IdKind::kAppEvent, subscription));
  info.GetReturnValue().Set(v8::Undefined(isolate));
}

// static
void Runtime::AppNewWindowAnswer(
    const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  Runtime* self = Get();
  if (!self || request == 0) {
    return;
  }
  v8::Isolate* isolate = info.GetIsolate();
  WindowOp ask;
  bool open = false;
  if (info.Length() > 0 && !info[0]->IsNull() && !info[0]->IsUndefined()) {
    // The options of `open`, read here where the isolate is: the UI thread
    // takes the ask as it is (1604). A bad option is a TypeError of the
    // script, and the ask stays pending for its deadline.
    WindowOp seed;
    seed.cap = AppPageCap();
    seed.caller_cap = AllCap();
    seed.caller_is_host = true;
    std::string error;
    if (!ReadWindowOp(self->plugin_context(), info[0], &seed, &ask, &error)) {
      RefuseIfNoPending(isolate, error);
      return;
    }
    open = true;
  }
  if (self->terminate_requested_.load() || !self->services_.new_window_answer) {
    return;
  }
  // The verdict lands on the ask before the UI thread hears of it: an
  // accepted ask is the one that makes a window, a refused one is a no, and
  // the first verdict wins over the deadline (1604).
  AppEvents::Get().AnswerAsk(request, open);
  self->services_.new_window_answer.Run(request, open, std::move(ask));
}

// static
void Runtime::AppPreventQuit(const v8::FunctionCallbackInfo<v8::Value>& info) {
  const uint64_t request = AskOf(info.Data());
  if (request != 0) {
    AppEvents::Get().AnswerAsk(request, false);
  }
}

void Runtime::PluginsLoaded(uint64_t load_id,
                            const std::vector<std::string>& name_li,
                            PluginLoadResult result) {
  // The names are on their way no more: the modules of the ones that loaded
  // are importable from here (1609).
  for (const std::string& name : name_li) {
    const auto at = plugin_wait_li_.find(name);
    if (at == plugin_wait_li_.end()) {
      continue;
    }
    if (--at->second == 0) {
      plugin_wait_li_.erase(at);
    }
    if (result.error.empty()) {
      plugin_allow_li_.insert(name);
    }
  }
  // The promise of the load is settled here, where the isolate is: the UI
  // thread answered, and the script hears of it on its own thread. The node
  // leaves the table first: settling it may run the microtasks of the script.
  auto node = plugin_li_.extract(load_id);
  if (node.empty() || !isolate_) {
    return;
  }
  {
    v8::Isolate::Scope isolate_scope(isolate_);
    v8::HandleScope handle_scope(isolate_);
    v8::Local<v8::Context> context = context_.Get(isolate_);
    v8::Context::Scope context_scope(context);
    v8::Local<v8::Promise::Resolver> resolver =
        v8::Local<v8::Promise::Resolver>::Cast(node.mapped().Get(isolate_));
    if (result.error.empty()) {
      resolver->Resolve(context, v8::Undefined(isolate_)).Check();
    } else {
      resolver->Reject(context, ErrorOf(isolate_, result.error)).Check();
    }
  }
  if (!terminate_requested_.load()) {
    isolate_->PerformMicrotaskCheckpoint();
  }
  FlushUnhandled();
}

}  // namespace web0::host
