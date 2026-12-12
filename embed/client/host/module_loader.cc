#include "web0/client/host/module_loader.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/memory/ref_counted_memory.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-external.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/plugin/cap.h"
#include "web0/client/host/runtime.h"
#include "web0/client/site.h"
#include "web0/include/web0_site.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/v8_util.h"

namespace web0::host {

namespace {

// The scheme and the prefix of a module the client brings: `web0:<name>`.
constexpr std::string_view kBuiltinScheme = "web0";
constexpr std::string_view kBuiltinPrefix = "web0:";

// The text of a V8 value, empty where it is not a string.
std::string TextOf(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  v8::String::Utf8Value text(isolate, value);
  return std::string(web0::TextOf(*text, text.length()));
}

// Throws an Error with `text`.
void Throw(v8::Isolate* isolate, std::string_view text) {
  isolate->ThrowException(v8::Exception::Error(StringOf(isolate, text)));
}

// A rejected promise with `text`.
v8::MaybeLocal<v8::Promise> Rejected(v8::Local<v8::Context> context,
                                     std::string_view text) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    // The caller gets an empty result in place of a promise; V8 requires the
    // pending exception that says why.
    Throw(isolate, text);
    return v8::MaybeLocal<v8::Promise>();
  }
  v8::Local<v8::String> message = StringOf(isolate, text);
  resolver->Reject(context, v8::Exception::Error(message)).IsNothing();
  return resolver->GetPromise();
}

// The ModuleLoader a context belongs to.
ModuleLoader* LoaderOf(v8::Local<v8::Context> context) {
  return static_cast<ModuleLoader*>(context->GetAlignedPointerFromEmbedderData(
      kLoaderSlot, v8::kEmbedderDataTypeTagDefault));
}

}  // namespace

// What a dynamic import waits on: the promise that settles with the
// namespace of the module, and the module it belongs to.
struct ModuleLoader::ImportState {
  ModuleLoader* loader;
  std::string key;
  v8::Global<v8::Promise::Resolver> resolver;
  v8::Global<v8::Module> module;
};

ModuleLoader::ModuleLoader(v8::Isolate* isolate,
                           v8::Local<v8::Context> context,
                           Site* site,
                           Runtime* runtime)
    : isolate_(isolate),
      context_(isolate, context),
      site_(site),
      runtime_(runtime) {
  context->SetAlignedPointerInEmbedderDataV2(kLoaderSlot, this,
                                             v8::kEmbedderDataTypeTagDefault);
}

ModuleLoader::~ModuleLoader() = default;

void ModuleLoader::Reset() {
  // Only from Runtime::Stop, after the entry and every import finished: no
  // microtask runs past this call, so the closures of the pending imports
  // never read a state freed here.
  for (ImportState* state : pending_) {
    state->resolver.Reset();
    state->module.Reset();
    delete state;
  }
  pending_.clear();
  evaluating_.clear();
  if (!context_.IsEmpty()) {
    context_.Get(isolate_)->SetAlignedPointerInEmbedderDataV2(
        kLoaderSlot, nullptr, v8::kEmbedderDataTypeTagDefault);
  }
  cache_.clear();
  context_.Reset();
}

void ModuleLoader::Forget(ImportState* state) {
  std::erase(pending_, state);
  evaluating_.erase(state->key);
  delete state;
}

v8::MaybeLocal<v8::Module> ModuleLoader::Load(const GURL& url) {
  if (url.is_valid() && url.SchemeIs(kBuiltinScheme)) {
    return LoadBuiltin(url);
  }
  if (!url.is_valid() || !Site::IsOrigin(url::Origin::Create(url))) {
    Throw(isolate_,
          "not a module of app://localhost: " + url.possibly_invalid_spec());
    return v8::MaybeLocal<v8::Module>();
  }
  const std::string key = url.spec();
  auto at = cache_.find(key);
  if (at != cache_.end()) {
    return at->second.Get(isolate_);
  }

  SiteAnswer answer = site_->Read(url.path());
  if (answer.kind() != WEB0_SITE_FILE) {
    Throw(isolate_, "cannot read " + key + ": " + std::string(answer.why()));
    return v8::MaybeLocal<v8::Module>();
  }
  scoped_refptr<base::RefCountedMemory> bytes = answer.TakeBytes();
  if (!bytes) {
    Throw(isolate_, "the module could not be read: " + key);
    return v8::MaybeLocal<v8::Module>();
  }
  v8::Local<v8::String> source;
  if (!v8::String::NewFromUtf8(isolate_,
                               reinterpret_cast<const char*>(bytes->data()),
                               v8::NewStringType::kNormal, bytes->size())
           .ToLocal(&source)) {
    return v8::MaybeLocal<v8::Module>();
  }
  // The name is the URL: it is what an error and import.meta.url show.
  const v8::ScriptOrigin origin(StringOf(isolate_, key), 0, 0, false, -1,
                                v8::Local<v8::Value>(), false, false, true);
  v8::ScriptCompiler::Source text(source, origin);
  v8::Local<v8::Module> module;
  if (!v8::ScriptCompiler::CompileModule(isolate_, &text).ToLocal(&module)) {
    return v8::MaybeLocal<v8::Module>();
  }
  cache_.emplace(key, v8::Global<v8::Module>(isolate_, module));
  return module;
}

v8::MaybeLocal<v8::Module> ModuleLoader::LoadBuiltin(const GURL& url) {
  // `web0:window`, `web0:window/` and `web0://window/` are one module: both
  // loaders parse the name with the same rule, and one cache key names it.
  const std::string name = BuiltinNameOfUrl(url.spec());
  if (name.empty()) {
    Throw(isolate_, "no module of the client named " + name);
    return v8::MaybeLocal<v8::Module>();
  }
  const BuiltinModule* builtin =
      FindBuiltin(name, BuiltinPlatformOfBuild());
  if (!builtin) {
    return LoadPluginModule(name);
  }
  // `web0://window/` and `web0:window` are the same module: one cache key.
  const std::string key = std::string(kBuiltinPrefix) + name;
  const auto at = cache_.find(key);
  if (at != cache_.end()) {
    return at->second.Get(isolate_);
  }
  // The startup script is the host: it holds every capability, so the table
  // gives it every export of the table that belongs to the main script.
  std::vector<v8::Local<v8::String>> export_name_li;
  for (const BuiltinExport* entry :
       CropBuiltin(*builtin, kCallerMain, AllCap(), BuiltinPlatformOfBuild())) {
    export_name_li.push_back(StringOf(isolate_, entry->name));
  }
  v8::Local<v8::Module> module = v8::Module::CreateSyntheticModule(
      isolate_, StringOf(isolate_, key), export_name_li,
      &ModuleLoader::EvaluateBuiltin);
  cache_.emplace(key, v8::Global<v8::Module>(isolate_, module));
  return module;
}

v8::MaybeLocal<v8::Promise> ModuleLoader::EvaluateBuiltin(
    v8::Local<v8::Context> context,
    v8::Local<v8::Module> module) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  ModuleLoader* self = LoaderOf(context);
  if (!self || !self->runtime_) {
    Throw(isolate, "the module loader is gone");
    return v8::MaybeLocal<v8::Promise>();
  }
  // The resource name is the canonical key: `web0:<name>`. The dispatch is by
  // the whole name, never by a substring.
  const std::string key = TextOf(isolate, module->GetResourceName());
  if (!key.starts_with(kBuiltinPrefix)) {
    Throw(isolate, "not a module of the client: " + key);
    return v8::MaybeLocal<v8::Promise>();
  }
  const std::string name = key.substr(kBuiltinPrefix.size());
  const BuiltinModule* builtin =
      FindBuiltin(name, BuiltinPlatformOfBuild());
  if (!builtin) {
    Throw(isolate, "no module of the client named " + name);
    return v8::MaybeLocal<v8::Promise>();
  }
  for (const BuiltinExport* entry :
       CropBuiltin(*builtin, kCallerMain, AllCap(), BuiltinPlatformOfBuild())) {
    v8::Local<v8::String> key_text = StringOf(isolate, entry->name);
    v8::Local<v8::Value> value;
    if (!self->runtime_->MakeBuiltinExport(name, entry->name, context)
             .ToLocal(&value)) {
      return v8::MaybeLocal<v8::Promise>();
    }
    module->SetSyntheticModuleExport(isolate, key_text, value).Check();
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return v8::MaybeLocal<v8::Promise>();
  }
  resolver->Resolve(context, v8::Undefined(isolate)).Check();
  return resolver->GetPromise();
}

v8::MaybeLocal<v8::Module> ModuleLoader::LoadPluginModule(
    std::string_view name) {
  // The startup script imports a plugin only after `loadPlugin` named it and
  // its load came back (1609): a name no call named, and one whose load is
  // still running, is no module of the client.
  switch (runtime_->PluginStateOf(name)) {
    case Runtime::PluginState::kLoading:
      Throw(isolate_, "the plugins are loading still: " + std::string(name));
      return v8::MaybeLocal<v8::Module>();
    case Runtime::PluginState::kNone:
      Throw(isolate_, "the startup script did not load the plugin " +
                          std::string(name));
      return v8::MaybeLocal<v8::Module>();
    case Runtime::PluginState::kLoaded:
      break;
  }
  const Plugin* plugin = PluginHost::Get().Find(name);
  if (!plugin) {
    Throw(isolate_, "no plugin is loaded as " + std::string(name));
    return v8::MaybeLocal<v8::Module>();
  }
  const std::string key = std::string(kBuiltinPrefix) + std::string(name);
  const auto at = cache_.find(key);
  if (at != cache_.end()) {
    return at->second.Get(isolate_);
  }
  // The context of the plugin side of the script comes with its first module,
  // after the last load: from here on the table of the plugins does not move
  // (1609).
  runtime_->plugin_context();
  std::vector<v8::Local<v8::String>> export_name_li;
  for (const PluginFunction& fn : plugin->fn_li) {
    if (IsFunctionExport(fn.name)) {
      export_name_li.push_back(StringOf(isolate_, fn.name));
    }
  }
  v8::Local<v8::Module> module = v8::Module::CreateSyntheticModule(
      isolate_, StringOf(isolate_, key), export_name_li,
      &ModuleLoader::EvaluatePlugin);
  cache_.emplace(key, v8::Global<v8::Module>(isolate_, module));
  return module;
}

v8::MaybeLocal<v8::Promise> ModuleLoader::EvaluatePlugin(
    v8::Local<v8::Context> context,
    v8::Local<v8::Module> module) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  ModuleLoader* self = LoaderOf(context);
  if (!self || !self->runtime_) {
    Throw(isolate, "the module loader is gone");
    return v8::MaybeLocal<v8::Promise>();
  }
  const std::string key = TextOf(isolate, module->GetResourceName());
  if (!key.starts_with(kBuiltinPrefix)) {
    Throw(isolate, "not a module of the client: " + key);
    return v8::MaybeLocal<v8::Promise>();
  }
  const std::string name = key.substr(kBuiltinPrefix.size());
  const Plugin* plugin = PluginHost::Get().Find(name);
  if (!plugin) {
    Throw(isolate, "no plugin is loaded as " + name);
    return v8::MaybeLocal<v8::Promise>();
  }
  // The object `__web0Bind` answers with: the same functions the page module
  // exports, bound to the context of the script (1609).
  v8::Local<v8::Object> object;
  if (!self->runtime_->plugin_context()->Bind(name).ToLocal(&object)) {
    return v8::MaybeLocal<v8::Promise>();
  }
  for (const PluginFunction& fn : plugin->fn_li) {
    if (!IsFunctionExport(fn.name)) {
      continue;
    }
    v8::Local<v8::String> key_text = StringOf(isolate, fn.name);
    v8::Local<v8::Value> value;
    if (!object->Get(context, key_text).ToLocal(&value)) {
      return v8::MaybeLocal<v8::Promise>();
    }
    module->SetSyntheticModuleExport(isolate, key_text, value).Check();
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return v8::MaybeLocal<v8::Promise>();
  }
  resolver->Resolve(context, v8::Undefined(isolate)).Check();
  return resolver->GetPromise();
}

v8::MaybeLocal<v8::String> ModuleLoader::ResolveUrl(
    v8::Local<v8::Context> context,
    v8::Local<v8::Value> referrer,
    v8::Local<v8::String> specifier) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  const std::string from = TextOf(isolate, referrer);
  const std::string spec = TextOf(isolate, specifier);
  // A module the client brings has no site: its URL stands as it is.
  if (spec.starts_with(kBuiltinPrefix)) {
    return StringOf(isolate, spec);
  }
  if (from.empty()) {
    Throw(isolate, "a module with no URL imported " + spec);
    return v8::MaybeLocal<v8::String>();
  }
  const GURL url = GURL(from).Resolve(spec);
  if (!Site::IsOrigin(url::Origin::Create(url))) {
    Throw(isolate, "a module outside app://localhost: " + spec);
    return v8::MaybeLocal<v8::String>();
  }
  return StringOf(isolate, url.spec());
}

v8::MaybeLocal<v8::Module> ModuleLoader::Resolve(
    v8::Local<v8::Context> context,
    v8::Local<v8::String> specifier,
    v8::Local<v8::FixedArray> /* attributes */,
    v8::Local<v8::Module> referrer) {
  ModuleLoader* self = LoaderOf(context);
  if (!self) {
    Throw(v8::Isolate::GetCurrent(), "the module loader is gone");
    return v8::MaybeLocal<v8::Module>();
  }
  v8::Local<v8::String> url;
  if (!ResolveUrl(context, referrer->GetResourceName(), specifier)
           .ToLocal(&url)) {
    return v8::MaybeLocal<v8::Module>();
  }
  return self->Load(GURL(TextOf(v8::Isolate::GetCurrent(), url)));
}

v8::MaybeLocal<v8::Promise> ModuleLoader::Import(
    v8::Local<v8::Context> context,
    v8::Local<v8::Data> /* host_defined_options */,
    v8::Local<v8::Value> resource_name,
    v8::Local<v8::String> specifier,
    v8::Local<v8::FixedArray> /* attributes */) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  if (isolate->IsExecutionTerminating()) {
    return v8::MaybeLocal<v8::Promise>();
  }
  ModuleLoader* self = LoaderOf(context);
  if (!self) {
    return Rejected(context, "the module loader is gone");
  }
  v8::TryCatch try_catch(isolate);
  v8::Local<v8::String> url;
  if (!ResolveUrl(context, resource_name, specifier).ToLocal(&url)) {
    const std::string why = TextOf(isolate, try_catch.Exception());
    try_catch.Reset();
    return Rejected(context, why);
  }
  v8::Local<v8::Promise> promise;
  if (!self->ImportAt(GURL(TextOf(isolate, url))).ToLocal(&promise)) {
    const std::string why = try_catch.HasCaught()
                                ? TextOf(isolate, try_catch.Exception())
                                : "the module did not load";
    try_catch.Reset();
    return Rejected(context, why);
  }
  return promise;
}

v8::MaybeLocal<v8::Promise> ModuleLoader::ImportAt(const GURL& url) {
  v8::Local<v8::Context> context = context_.Get(isolate_);
  v8::Local<v8::Module> module;
  if (!Load(url).ToLocal(&module)) {
    return v8::MaybeLocal<v8::Promise>();
  }
  // A module never instantiated is instantiated here. Evaluate answers the
  // promise of an evaluation in flight, and the namespace of one already
  // done.
  switch (module->GetStatus()) {
    case v8::Module::kErrored: {
      v8::Local<v8::Value> error = module->GetException();
      return Rejected(context, error.IsEmpty()
                                   ? "the module failed: " + url.spec()
                                   : TextOf(isolate_, error));
    }
    case v8::Module::kUninstantiated:
      if (module->InstantiateModule(context, &ModuleLoader::Resolve)
              .IsNothing()) {
        return v8::MaybeLocal<v8::Promise>();
      }
      break;
    case v8::Module::kInstantiated:
    case v8::Module::kInstantiating:
    case v8::Module::kEvaluating:
    case v8::Module::kEvaluated:
      break;
  }
  return Evaluate(module);
}

v8::MaybeLocal<v8::Promise> ModuleLoader::Evaluate(v8::Local<v8::Module> module) {
  const std::string key = TextOf(isolate_, module->GetResourceName());
  // The loader evaluates a module once: a module that is still evaluating
  // answers the promise every importer waits on.
  if (const auto at = evaluating_.find(key); at != evaluating_.end()) {
    return at->second->resolver.Get(isolate_)->GetPromise();
  }
  v8::Local<v8::Context> context = context_.Get(isolate_);
  const v8::Module::Status status = module->GetStatus();
  // A module already evaluated gives its namespace at once.
  if (status == v8::Module::kEvaluated) {
    v8::Local<v8::Promise::Resolver> done;
    if (!v8::Promise::Resolver::New(context).ToLocal(&done)) {
      return v8::MaybeLocal<v8::Promise>();
    }
    done->Resolve(context, module->GetModuleNamespace()).Check();
    return done->GetPromise();
  }
  // A module on the stack of an evaluation the loader did not start cannot
  // be evaluated again: V8 keeps the promise of that evaluation to itself.
  if (status == v8::Module::kEvaluating ||
      status == v8::Module::kInstantiating) {
    Throw(isolate_, "the module is being evaluated: " + key);
    return v8::MaybeLocal<v8::Promise>();
  }
  v8::Local<v8::Promise::Resolver> resolver;
  if (!v8::Promise::Resolver::New(context).ToLocal(&resolver)) {
    return v8::MaybeLocal<v8::Promise>();
  }
  auto* state = new ImportState{
      this,
      key,
      v8::Global<v8::Promise::Resolver>(isolate_, resolver),
      v8::Global<v8::Module>(isolate_, module),
  };
  pending_.push_back(state);
  // Registered before Evaluate: a module that imports itself while its body
  // runs finds the promise, and no second Evaluate starts.
  evaluating_.emplace(key, state);
  v8::Local<v8::Promise> evaluated;
  if (!module->Evaluate(context).ToLocal(&evaluated)) {
    Forget(state);
    return v8::MaybeLocal<v8::Promise>();
  }
  auto on_ok = v8::Function::New(
      context,
      [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        v8::Isolate* isolate = info.GetIsolate();
        v8::Local<v8::Context> context = isolate->GetCurrentContext();
        auto* state =
            static_cast<ImportState*>(info.Data().As<v8::External>()->Value(
                v8::kExternalPointerTypeTagDefault));
        v8::Local<v8::Module> module = state->module.Get(isolate);
        state->resolver.Get(isolate)
            ->Resolve(context, module->GetModuleNamespace())
            .IsNothing();
        state->loader->Forget(state);
      },
      v8::External::New(isolate_, state, v8::kExternalPointerTypeTagDefault));
  auto on_err = v8::Function::New(
      context,
      [](const v8::FunctionCallbackInfo<v8::Value>& info) {
        v8::Isolate* isolate = info.GetIsolate();
        v8::Local<v8::Context> context = isolate->GetCurrentContext();
        auto* state =
            static_cast<ImportState*>(info.Data().As<v8::External>()->Value(
                v8::kExternalPointerTypeTagDefault));
        state->resolver.Get(isolate)->Reject(context, info[0]).IsNothing();
        state->loader->Forget(state);
      },
      v8::External::New(isolate_, state, v8::kExternalPointerTypeTagDefault));
  if (on_ok.IsEmpty() || on_err.IsEmpty() ||
      evaluated->Then(context, on_ok.ToLocalChecked(), on_err.ToLocalChecked())
          .IsEmpty()) {
    Forget(state);
    Throw(isolate_, "the import promise could not be chained: " + key);
    return v8::MaybeLocal<v8::Promise>();
  }
  return resolver->GetPromise();
}

}  // namespace web0::host
