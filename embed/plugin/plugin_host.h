#ifndef WEB0_PLUGIN_PLUGIN_HOST_H_
#define WEB0_PLUGIN_PLUGIN_HOST_H_

#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/native_library.h"
#include "base/synchronization/lock.h"
#include "v8/include/v8-fast-api-calls.h"
#include "web0/include/web0_plugin.h"

namespace web0 {

// The scheme of the plugin modules, fixed in the client (0302).
inline constexpr char kPluginScheme[] = "web0";

// One function a plugin registered: the name a page imports, the tags and
// names of its arguments, and the entry the renderer calls.
struct PluginFunction {
  std::string name;
  std::vector<web0_pl_tag_t> arg_tag_li;
  std::vector<std::string> arg_name_li;
  web0_pl_tag_t ret_tag = WEB0_PL_TAG_NONE;
  web0_pl_fn_t entry = nullptr;
  // The fast entry of 0307, where the tags of the descriptor describe one
  // and the plugin declares it, else null.
  void* fast_entry = nullptr;
  // The binding of the fast entry for the template of the function, a null
  // binding where there is none. The entry is the one of this function: the
  // functions of one signature share the information of the call behind it,
  // which lives for the process, as V8 caches the address the template names.
  v8::CFunction c_fn;
};

// A plugin loaded in the process, as the browser loaded it. The renderer
// reads it: the table does not change after the startup. `fn_at` and `obj_at`
// find one entry in the vectors without a scan.
struct Plugin {
  std::string name;
  // The library the plugin came from, kept loaded for the process.
  base::NativeLibrary library = nullptr;
  std::vector<PluginFunction> fn_li;
  std::map<std::string, size_t, std::less<>> fn_at;
  // The types the plugin holds. Kept for the card that binds them (0304).
  std::vector<web0_pl_obj_desc_t> obj_li;
  std::map<const void*, size_t> obj_at;
  // The methods of each resource type, by the address of its `type_id` (0308).
  std::map<const void*, std::vector<PluginFunction>> method_li;
  web0_pl_context_fn_t context_created = nullptr;
  web0_pl_release_fn_t context_destroyed = nullptr;
};

// The entry of a plugin, the one a library names `web0_plugin_main` and a
// static entry of the SDK names `web0_plugin_static_<plugin_name>` (1401).
using PluginMainFn = int (*)(const web0_pl_host_t*, web0_pl_plugin_t*);

// The plugin modules of the process, loaded once on the UI thread before the
// first page and read from the renderer threads afterwards (0302). The table
// is only written before the first `PluginContext` exists: a plugin loaded
// while one does is refused, so a renderer never reads it as it moves. The
// count of live contexts is atomic; the table itself needs no lock under that
// invariant.
class PluginHost {
 public:
  static PluginHost& Get();

  PluginHost(const PluginHost&) = delete;
  PluginHost& operator=(const PluginHost&) = delete;

  // Loads every name or path of `plugin_li`. A library that does not load, a
  // plugin that refuses the ABI, and a name already taken are logged and
  // skipped; the client goes on. A name the table holds is found here and no
  // library loads for it: the static ones the engine registered (1401), and
  // the dynamic ones of the paths its cfg carried. Nothing loads once a
  // context is alive: the table a renderer reads must not move. `config_dir`
  // is where a relative path of the config starts.
  void Load(const std::vector<std::string>& plugin_li,
            const base::FilePath& config_dir);

  // Registers the static plugin `name` with `entry`, the one a library names
  // `web0_plugin_main` (1401). The plugin joins the same table the loaded
  // libraries join, without a library of its own: a `loadPlugin` of the name
  // finds it there and loads nothing. A name that is taken, a name of the
  // client, and a plugin that refuses the host are logged and skipped. The
  // engine registers the static plugins of its cfg before the first window.
  void LoadStatic(std::string_view name, PluginMainFn entry);

  // The plugin `name`, or null where none is loaded.
  const Plugin* Find(std::string_view name) const;

  // Whether `name` belongs to a module of the client: `window` and `app` are
  // builtins, and a plugin of one of those names is refused (1603).
  static bool IsReservedName(std::string_view name);

  // The resource type `type_id`, or null where no plugin registered it. A type
  // belongs to one plugin of the process.
  const web0_pl_obj_desc_t* FindObj(const void* type_id) const;

  // The methods of the resource type `type_id`, in the order the plugin
  // registered them; null for a type with none (0308). The table is written
  // while the plugin loads, so the caller must not change what it reads.
  std::vector<PluginFunction>* FindMethods(const void* type_id);

  const std::vector<Plugin>& plugin_li() const { return plugin_li_; }

  // The one host of the process. Public only so that the holder of the
  // singleton may make it.
  PluginHost();
  ~PluginHost();

  // The entries of the host table (plugin_env.cc): a plugin registers its
  // functions and its resource types through them while `Load` runs.
  web0_pl_status_t RegisterFn(const web0_pl_fn_desc_t* desc);
  web0_pl_status_t RegisterObj(const web0_pl_obj_desc_t* desc);
  // A method of a type of the plugin that is registering (0308): the
  // descriptor of a function whose arg 0 is the receiver.
  web0_pl_status_t RegisterMethod(const void* type_id,
                                  const web0_pl_fn_desc_t* desc);
  // The JS contexts alive in the process, and the two calls of their life.
  // `Load` refuses to change the table while one is alive.
  static int ContextCount();
  static void ContextCreated();
  static void ContextDestroyed();

 private:
  // The path of one entry of `plugin_li`, or empty where it cannot be one.
  base::FilePath PathOf(std::string_view name,
                        const base::FilePath& config_dir) const;

  // The part of a load the two kinds share (1401): the call of `entry`, the
  // checks of the table it fills, the registration of its functions, and the
  // append of what it built. `built` carries the library a dynamic load
  // keeps, and stays without one for a static entry; `from` is what the log
  // names the plugin by. False where the plugin refused the host or its name
  // is not one to keep. The caller holds `load_lock_` and sees no context.
  bool LoadEntry(Plugin* built, PluginMainFn entry, const std::string& from);

  // Guards the table and the count of contexts: `Load` holds it while it
  // checks the count and appends, and a context takes it while it changes the
  // count. The table a renderer reads is written in no other window.
  base::Lock load_lock_;
  std::vector<Plugin> plugin_li_;
  std::map<std::string, size_t, std::less<>> plugin_at_;
  // The resource types of the process, by the address of the static that names
  // them, as the indexes of the plugin and of the descriptor in it.
  std::map<const void*, std::pair<size_t, size_t>> obj_at_;
  // Each path is loaded once; a second Load is a no-op for it.
  std::set<base::FilePath> loaded_path_li_;
  // The plugin whose registration calls are running, and the one it builds.
  Plugin* loading_plugin_ = nullptr;
};

// Reads the descriptor of a function, or of a method whose arg 0 is the
// receiver, into `fn`: the checks both registration calls make, and the read
// of the fast entry that a lying shape refuses (0311). The tests call it
// directly; a host of the client reads the shape through `RegisterFn` and
// `RegisterMethod`.
bool ReadFunction(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn);

// Whether the name of a plugin function is one an ES module may export: an
// identifier that is no word of the language, and not the binding a module
// source keeps its object in. The loader of a page and the loader of the
// startup script write one export per such name (1609).
bool IsFunctionExport(std::string_view name);

}  // namespace web0

#endif  // WEB0_PLUGIN_PLUGIN_HOST_H_
