#include "web0/plugin/plugin_host.h"

#include <algorithm>
#include <atomic>
#include <set>
#include <string>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/native_library.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "build/build_config.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/fast_call.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_env.h"

namespace web0 {

namespace {

// Whether `name` is the name of a module: the lower case, the digits and the
// underscore, opening on a letter or an underscore, as the policy names it.
bool IsModuleName(std::string_view name) {
  const auto start = [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; };
  return !name.empty() && start(name.front()) &&
         std::all_of(name.begin() + 1, name.end(), [&](char c) {
           return start(c) || (c >= '0' && c <= '9');
         });
}

// Whether a name of `plugin_li` is a path rather than a module name: it has a
// separator of the file system, or an extension.
bool IsPath(std::string_view name) {
  return name.find('/') != std::string_view::npos ||
         name.find('\\') != std::string_view::npos ||
         base::FilePath::FromUTF8Unsafe(name).Extension() !=
             base::FilePath::StringType();
}

// A tag a function or a method takes for an argument, or answers with.
bool ValueTagOkay(web0_pl_tag_t tag) {
  return (tag >= WEB0_PL_TAG_BOOL && tag <= WEB0_PL_TAG_STR) ||
         tag == WEB0_PL_TAG_VALUE || tag == WEB0_PL_TAG_FN;
}

// The words a module may not name a binding. Sorted, for the search by half.
constexpr std::string_view kReservedLi[] = {
    "await",     "break",    "case",       "catch",  "class",   "const",
    "continue",  "debugger", "default",    "delete", "do",      "else",
    "enum",      "export",   "extends",    "false",  "finally", "for",
    "function",  "if",       "implements", "import", "in",      "instanceof",
    "interface", "let",      "new",        "null",   "package", "private",
    "protected", "public",   "return",     "static", "super",   "switch",
    "this",      "throw",    "true",       "try",    "typeof",  "var",
    "void",      "while",    "with",       "yield",
};

bool IsReserved(std::string_view name) {
  return std::binary_search(std::begin(kReservedLi), std::end(kReservedLi),
                            name);
}

}  // namespace

bool IsFunctionExport(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  const auto is_start = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           c == '$';
  };
  const auto is_rest = [&](char c) {
    return is_start(c) || (c >= '0' && c <= '9');
  };
  return is_start(name.front()) &&
         std::all_of(name.begin() + 1, name.end(), is_rest) &&
         !IsReserved(name) && name != "__web0_m";
}

// The descriptor of a function, or of a method whose arg 0 is the receiver,
// read into `fn`: the checks both registration calls make.
bool ReadFunction(const web0_pl_fn_desc_t* desc,
                  bool method,
                  PluginFunction* fn) {
  if (!desc || !fn) {
    return false;
  }
  // The descriptor must be the one of this ABI: the version and the length
  // both equal what the header declares.
  if (!Exact(*desc)) {
    return false;
  }
  if (!desc->name || desc->name[0] == '\0' || !desc->entry ||
      desc->argc > WEB0_PL_MAX_ARGS || (desc->argc != 0 && !desc->arg_tag_li)) {
    return false;
  }
  // A method names the receiver of the call in arg 0, and a receiver is a
  // wrapper object of a resource.
  if (method &&
      (desc->argc == 0 ||
       UNSAFE_BUFFERS(desc->arg_tag_li[0]) != WEB0_PL_TAG_RES)) {
    return false;
  }
  // A function answers with a scalar, a value of JS, a function the page
  // handed over, or the future of an async one (0306). A resource and a buffer
  // to write cross as arguments of a function, and the host makes none of them,
  // so no function answers with one.
  if (desc->ret_tag != WEB0_PL_TAG_NONE &&
      desc->ret_tag != WEB0_PL_TAG_FUTURE && !ValueTagOkay(desc->ret_tag)) {
    return false;
  }
  for (uint32_t at = 0; at < desc->argc; ++at) {
    const web0_pl_tag_t tag = UNSAFE_BUFFERS(desc->arg_tag_li[at]);
    if (!ValueTagOkay(tag) && tag != WEB0_PL_TAG_RES &&
        tag != WEB0_PL_TAG_BUF_MUT) {
      return false;
    }
  }
  // The names of the arguments make the message of a TypeError; a descriptor
  // that names none registers without them.
  const bool named = desc->arg_name_li != nullptr;
  fn->name = desc->name;
  fn->ret_tag = desc->ret_tag;
  fn->entry = desc->entry;
  fn->arg_tag_li.clear();
  fn->arg_name_li.clear();
  fn->arg_tag_li.reserve(desc->argc);
  fn->arg_name_li.reserve(named ? desc->argc : 0);
  for (uint32_t at = 0; at < desc->argc; ++at) {
    fn->arg_tag_li.push_back(UNSAFE_BUFFERS(desc->arg_tag_li[at]));
    if (named) {
      const char* name = UNSAFE_BUFFERS(desc->arg_name_li[at]);
      fn->arg_name_li.emplace_back(name ? name : "");
    }
  }
  // A signature the host keeps slow registers with the slow entry alone.
  if (desc->fast_entry) {
    FastOf(desc, method, fn);
  }
  return true;
}

// The contexts alive in the process: a plugin table may only be written while
// there is none.
std::atomic<int>& ContextCountStorage() {
  static std::atomic<int> count{0};
  return count;
}

// static
int PluginHost::ContextCount() {
  return ContextCountStorage().load(std::memory_order_acquire);
}

// static
void PluginHost::ContextCreated() {
  base::AutoLock lock(Get().load_lock_);
  ContextCountStorage().fetch_add(1, std::memory_order_acq_rel);
}

// static
void PluginHost::ContextDestroyed() {
  base::AutoLock lock(Get().load_lock_);
  ContextCountStorage().fetch_sub(1, std::memory_order_acq_rel);
}

// static
PluginHost& PluginHost::Get() {
  static base::NoDestructor<PluginHost> host;
  return *host;
}

PluginHost::~PluginHost() = default;

PluginHost::PluginHost() = default;

bool PluginHost::LoadEntry(Plugin* built, PluginMainFn entry,
                           const std::string& from) {
  web0_pl_plugin_t plugin = {};
  plugin.abi_version = WEB0_PL_ABI_VERSION;
  plugin.struct_size = sizeof(plugin);
  // The table of the host is a static of the process: it is always there.
  const web0_pl_host_t* host = PluginHostTable();
  loading_plugin_ = built;
  const int status = entry(host, &plugin);
  loading_plugin_ = nullptr;
  if (status != WEB0_PL_OK || !Exact(plugin) || !plugin.plugin_name ||
      plugin.plugin_name[0] == '\0') {
    // Both versions in the log: the numbers say which side is behind.
    LOG(WARNING) << "web0: the plugin refused the host: " << from << ", "
                 << base::StringPrintf("plugin ABI 0x%08x, host ABI 0x%08x",
                                       plugin.abi_version,
                                       WEB0_PL_ABI_VERSION);
    return false;
  }
  built->name = plugin.plugin_name;
  if (!IsModuleName(built->name)) {
    LOG(WARNING) << "web0: the plugin name is not a module name: "
                 << built->name;
    return false;
  }
  if (IsReservedName(built->name)) {
    LOG(WARNING) << "web0: the plugin name is a module of the client: "
                 << built->name;
    return false;
  }
  if (Find(built->name)) {
    LOG(WARNING) << "web0: a plugin of that name is already loaded: "
                 << built->name;
    return false;
  }
  built->context_created = plugin.context_created;
  built->context_destroyed = plugin.context_destroyed;
  if (plugin.register_fn) {
    loading_plugin_ = built;
    const int registered = plugin.register_fn(host);
    loading_plugin_ = nullptr;
    if (registered != WEB0_PL_OK) {
      LOG(WARNING) << "web0: the plugin did not register: " << built->name;
      return false;
    }
  }
  LOG(INFO) << "web0: the plugin " << built->name << " is loaded, "
            << built->fn_li.size() << " function(s), " << built->obj_li.size()
            << " resource type(s)";
  // The types of the plugin join the table of the process, which no context
  // reads yet.
  const size_t at = plugin_li_.size();
  for (size_t index = 0; index < built->obj_li.size(); ++index) {
    obj_at_.emplace(built->obj_li[index].type_id,
                    std::pair<size_t, size_t>(at, index));
  }
  plugin_at_.emplace(built->name, at);
  plugin_li_.push_back(std::move(*built));
  return true;
}

void PluginHost::LoadStatic(std::string_view name, PluginMainFn entry) {
  // One critical section, the one of `Load`: the static entries and the
  // loaded libraries write one table, and a context never sees it move.
  base::AutoLock lock(load_lock_);
  if (ContextCount() > 0) {
    // A renderer may read the table already: a plugin that joined it now would
    // move the entries under it.
    LOG(WARNING) << "web0: the plugin table does not change once a context is "
                    "alive";
    return;
  }
  // The name the host declares is what the log goes by; the name the plugin
  // answers with is the one the table keeps, and `LoadEntry` checks it the
  // way it checks a library's. A name the table holds already is refused
  // here, as a second registration of the same entry is.
  if (Find(name)) {
    LOG(WARNING) << "web0: a plugin of that name is already loaded: " << name;
    return;
  }
  Plugin built;
  LoadEntry(&built, entry, std::string(name));
}

void PluginHost::Load(const std::vector<std::string>& plugin_li,
                      const base::FilePath& config_dir) {
  // One critical section: a context that came up cannot slip between the
  // count and the appends below, and a renderer never reads a table that moves.
  base::AutoLock lock(load_lock_);
  if (ContextCount() > 0) {
    // A renderer may read the table already: a plugin that joined it now would
    // move the entries under it.
    LOG(WARNING) << "web0: the plugin table does not change once a context is "
                    "alive";
    return;
  }
  for (const std::string& name : plugin_li) {
    // `window` and `app` are the modules of the client (1603): a library of
    // that name is refused, and the builtin stays what the name answers.
    if (IsReservedName(name)) {
      LOG(WARNING) << "web0: the plugin name is a module of the client: "
                   << name;
      continue;
    }
    // A name the table holds is a plugin of the process already: the static
    // ones the engine registered (1401), and the dynamic ones of the paths
    // its cfg carried. No library loads for it, and the entry the table has
    // stays; a library that answers with a name the table holds is refused
    // in `LoadEntry` below, as a second registration of it is.
    if (Find(name)) {
      LOG(INFO) << "web0: the plugin is in the table already: " << name;
      continue;
    }
    base::FilePath path = PathOf(name, config_dir);
    if (path.empty()) {
      LOG(WARNING) << "web0: the plugin has no path: " << name;
      continue;
    }
    path = base::MakeAbsoluteFilePath(path);
    if (path.empty()) {
      LOG(WARNING) << "web0: the plugin path cannot be resolved: " << name;
      continue;
    }
    if (!loaded_path_li_.insert(path).second) {
      LOG(INFO) << "web0: the plugin is loaded once: " << path;
      continue;
    }
    base::NativeLibraryLoadError error;
    base::NativeLibrary library = base::LoadNativeLibrary(path, &error);
    if (!library) {
      LOG(WARNING) << "web0: the plugin does not load: " << path << ", "
                   << error.ToString();
      continue;
    }
    void* symbol =
        base::GetFunctionPointerFromNativeLibrary(library, "web0_plugin_main");
    if (!symbol) {
      // The library stays loaded for the life of the process, as every one
      // does; it just has nothing to register.
      LOG(WARNING) << "web0: the library has no web0_plugin_main: " << path;
      continue;
    }
    auto main = reinterpret_cast<PluginMainFn>(symbol);
    Plugin built;
    built.library = library;
    LoadEntry(&built, main, path.AsUTF8Unsafe());
  }
}

const Plugin* PluginHost::Find(std::string_view name) const {
  const auto at = plugin_at_.find(name);
  return at == plugin_at_.end() ? nullptr : &plugin_li_[at->second];
}

// static
bool PluginHost::IsReservedName(std::string_view name) {
  return IsBuiltinName(name);
}

const web0_pl_obj_desc_t* PluginHost::FindObj(const void* type_id) const {
  if (!type_id) {
    return nullptr;
  }
  const auto at = obj_at_.find(type_id);
  return at == obj_at_.end()
             ? nullptr
             : &plugin_li_[at->second.first].obj_li[at->second.second];
}

std::vector<PluginFunction>* PluginHost::FindMethods(const void* type_id) {
  if (!type_id) {
    return nullptr;
  }
  const auto at = obj_at_.find(type_id);
  if (at == obj_at_.end()) {
    return nullptr;
  }
  Plugin& plugin = plugin_li_[at->second.first];
  const auto found = plugin.method_li.find(type_id);
  return found == plugin.method_li.end() ? nullptr : &found->second;
}

web0_pl_status_t PluginHost::RegisterFn(const web0_pl_fn_desc_t* desc) {
  PluginFunction fn;
  if (!loading_plugin_ || !ReadFunction(desc, /*method=*/false, &fn)) {
    return WEB0_PL_ERR_ARG;
  }
  if (loading_plugin_->fn_at.contains(fn.name)) {
    return WEB0_PL_ERR_ARG;
  }
  loading_plugin_->fn_at.emplace(fn.name, loading_plugin_->fn_li.size());
  loading_plugin_->fn_li.push_back(std::move(fn));
  return WEB0_PL_OK;
}

web0_pl_status_t PluginHost::RegisterMethod(const void* type_id,
                                            const web0_pl_fn_desc_t* desc) {
  PluginFunction fn;
  if (!loading_plugin_ || !type_id ||
      !ReadFunction(desc, /*method=*/true, &fn)) {
    return WEB0_PL_ERR_ARG;
  }
  // A method is a property of the prototype: it names no part of the object a
  // page may not write.
  if (fn.name == "constructor" || fn.name == "__proto__" ||
      fn.name == "prototype") {
    return WEB0_PL_ERR_ARG;
  }
  // A method is of a type this plugin registered already: the wrapper objects
  // of another type never carry it.
  if (!loading_plugin_->obj_at.contains(type_id)) {
    return WEB0_PL_ERR_ARG;
  }
  std::vector<PluginFunction>& method_li =
      loading_plugin_->method_li[type_id];
  if (std::any_of(method_li.begin(), method_li.end(),
                  [&fn](const PluginFunction& other) {
                    return other.name == fn.name;
                  })) {
    return WEB0_PL_ERR_ARG;
  }
  method_li.push_back(std::move(fn));
  return WEB0_PL_OK;
}

web0_pl_status_t PluginHost::RegisterObj(const web0_pl_obj_desc_t* desc) {
  if (!desc || !loading_plugin_ || !Exact(*desc)) {
    return WEB0_PL_ERR_ARG;
  }
  if (!desc->type_name || !desc->type_id) {
    return WEB0_PL_ERR_ARG;
  }
  // A type of the process belongs to one plugin: another one of the same id is
  // a refusal, not a second name of the same state.
  if (loading_plugin_->obj_at.contains(desc->type_id) ||
      obj_at_.contains(desc->type_id)) {
    return WEB0_PL_ERR_ARG;
  }
  loading_plugin_->obj_at.emplace(desc->type_id, loading_plugin_->obj_li.size());
  loading_plugin_->obj_li.push_back(*desc);
  return WEB0_PL_OK;
}

base::FilePath PluginHost::PathOf(std::string_view name,
                                  const base::FilePath& config_dir) const {
  const base::FilePath written = base::FilePath::FromUTF8Unsafe(name);
  if (IsPath(name)) {
    base::FilePath path =
        written.IsAbsolute() ? written : config_dir.Append(written);
    return path.NormalizePathSeparators();
  }
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  const std::string module(name);
#if BUILDFLAG(IS_WIN)
  const std::string file = base::StrCat({"web0_", module, ".dll"});
#elif BUILDFLAG(IS_IOS)
  const std::string file = base::StrCat({module, ".framework/", module});
#elif BUILDFLAG(IS_MAC)
  // A loadable module of the tree comes out as `.so` on every platform; a
  // plugin built as a dylib uses `.dylib`. Both are looked for.
  const std::string file = base::StrCat({"libweb0_", module, ".dylib"});
  const std::string alt = base::StrCat({"libweb0_", module, ".so"});
#else
  const std::string file = base::StrCat({"libweb0_", module, ".so"});
#endif
  const base::FilePath plugin_dir =
      exe_dir.Append(FILE_PATH_LITERAL("plugin")).Append(module);
  const base::FilePath in_dir = plugin_dir.Append(file);
  if (base::PathExists(in_dir)) {
    return in_dir;
  }
#if BUILDFLAG(IS_MAC)
  const base::FilePath in_dir_so = plugin_dir.Append(alt);
  if (base::PathExists(in_dir_so)) {
    return in_dir_so;
  }
  const base::FilePath flat_so = exe_dir.Append(alt);
  if (base::PathExists(flat_so)) {
    return flat_so;
  }
#endif
  return exe_dir.Append(file);
}

}  // namespace web0
