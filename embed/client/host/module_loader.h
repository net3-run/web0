#ifndef WEB0_CLIENT_HOST_MODULE_LOADER_H_
#define WEB0_CLIENT_HOST_MODULE_LOADER_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "base/memory/raw_ptr.h"
#include "build/build_config.h"
#include "url/gurl.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-persistent-handle.h"
#include "web0/web0_buildflags.h"

namespace web0 {
class Site;
struct BuiltinModule;
}  // namespace web0

namespace web0::host {

class ModuleCache;
class Runtime;

// The embedder data slot of the context that holds the ModuleLoader. Slot 0
// is the debugger's in V8 and gin; the runtime keeps 2.
inline constexpr int kLoaderSlot = 1;

// The ES modules of the startup script: the files of `app://localhost/`,
// the modules the client brings (`web0:window`, `web0:app`), and the plugins
// the script loaded with `loadPlugin` (1609). A module is compiled once and
// kept; a specifier resolves against the URL of the module that imports it.
// Nothing else outside the site is readable (1601).
class ModuleLoader {
 public:
  // `module_cache` is the code cache of the files of the site, shared with the
  // runtime: the synthetic modules of `web0:` never reach it (1901).
  ModuleLoader(v8::Isolate* isolate,
               v8::Local<v8::Context> context,
               Site* site,
               Runtime* runtime,
               ModuleCache* module_cache);
  ModuleLoader(const ModuleLoader&) = delete;
  ModuleLoader& operator=(const ModuleLoader&) = delete;
  ~ModuleLoader();

  // The module at `url`, compiled and kept. An empty result has a pending
  // exception that says what is wrong. `web0:window` and `web0:app` are the
  // modules the client itself brings, and `web0:<name>` is a plugin the script
  // loaded.
  v8::MaybeLocal<v8::Module> Load(const GURL& url);

#if BUILDFLAG(WEB0_DEV)
  // The compile of the entry of a reload (2005), from the bytes of the file as
  // they are now: no lookup in the table of the run, no entry added, nothing
  // evaluated. The code cache of the site is read the way a load reads it, so
  // the compile of the run that follows hits what this one warmed. An empty
  // result has a pending exception that says what is wrong.
  v8::MaybeLocal<v8::Module> Precheck(const GURL& url);
#endif

  // Evaluates `module` once: the result settles with its namespace, or with
  // its error. A second call while the evaluation runs answers the same
  // promise, and a module already evaluated answers its namespace at once.
  v8::MaybeLocal<v8::Promise> Evaluate(v8::Local<v8::Module> module);

  // Lets the modules and the context go, on the thread of the isolate.
  void Reset();

  // The callbacks V8 asks for.
  static v8::MaybeLocal<v8::Module> Resolve(
      v8::Local<v8::Context> context,
      v8::Local<v8::String> specifier,
      v8::Local<v8::FixedArray> attributes,
      v8::Local<v8::Module> referrer);
  static v8::MaybeLocal<v8::Promise> Import(
      v8::Local<v8::Context> context,
      v8::Local<v8::Data> host_defined_options,
      v8::Local<v8::Value> resource_name,
      v8::Local<v8::String> specifier,
      v8::Local<v8::FixedArray> attributes);

 private:
  struct ImportState;

  // One module of the loader: the module, and the builtin a synthetic one
  // binds its exports to, so that its evaluation dispatches without a second
  // lookup of the table of the client. A synthetic module of a plugin binds
  // by name, as its table grows while the script loads plugins (1609).
  struct Entry {
    v8::Global<v8::Module> module;
    const BuiltinModule* builtin = nullptr;
  };

  // The module at `url`, with a rejected promise where it does not load.
  v8::MaybeLocal<v8::Promise> ImportAt(const GURL& url);
  // The module of `web0:<name>`: a module of the client, or a plugin the
  // startup script loaded (1609). No file is read.
  v8::MaybeLocal<v8::Module> LoadBuiltin(const GURL& url);
  // The bytes of the file at `url`, as they are now, compiled: the read, the
  // code cache of the site and the compile that Load and Precheck share
  // (1901, 2005). Nothing is kept in the table of the run. An empty result
  // has a pending exception that says what is wrong.
  v8::MaybeLocal<v8::Module> CompileSiteModule(const GURL& url);
  // The module of the plugin `name`: the exports are the functions of the
  // plugin an ES module may name (1609).
  v8::MaybeLocal<v8::Module> LoadPluginModule(std::string_view name);
  // One synthetic module of the client under `key`: the exports named, and
  // one evaluate for the values of every module (1703). A null `builtin` is
  // a module of a plugin.
  v8::MaybeLocal<v8::Module> SyntheticModuleOf(
      std::string key,
      std::vector<v8::Local<v8::String>> export_name_li,
      const BuiltinModule* builtin);
  // The values of a synthetic module of the client: the object of a builtin
  // from `PluginContext::BindBuiltin`, the host functions of `web0:app`, or
  // the functions of a plugin.
  static v8::MaybeLocal<v8::Promise> EvaluateSynthetic(
      v8::Local<v8::Context> context,
      v8::Local<v8::Module> module);
  // The URL a specifier names, from the URL of the module that imports it.
  // Nothing, with a pending exception, where it names no URL of the site.
  static std::optional<GURL> ResolveUrl(v8::Local<v8::Value> referrer,
                                        v8::Local<v8::String> specifier);

  // A dynamic import whose promise has not settled. It is let go in Reset
  // where the runtime stops before the module does.
  void Forget(ImportState* state);

  v8::Isolate* isolate_;
  v8::Global<v8::Context> context_;
  raw_ptr<Site> site_;
  raw_ptr<Runtime> runtime_;
  // The code cache of the files of the site, from Runtime::Start to its Stop;
  // nothing where the client has no cache directory (1901). The synthetic
  // modules never reach it.
  raw_ptr<ModuleCache> module_cache_;
  absl::flat_hash_map<std::string, Entry> cache_;
  // The evaluations still in flight, by the name of their module: every
  // import of the module waits on one promise.
  absl::flat_hash_map<std::string, std::unique_ptr<ImportState>> evaluating_;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_MODULE_LOADER_H_
