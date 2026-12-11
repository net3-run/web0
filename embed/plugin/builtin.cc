#include "web0/plugin/builtin.h"

#include <algorithm>
#include <map>
#include <string>
#include <utility>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "build/build_config.h"

namespace web0 {

namespace {

// The exports of `web0:window` (1603). The page sees the primitives of 1302;
// the startup script only opens a window, as 1607 left it. The rest of the
// window API of 1303 and the life cycle of 1604 are not here yet.
constexpr BuiltinExport kWindowExportLi[] = {
    {"open", kCapWinCreate, kCallerMain | kCallerPage | kCallerWorker},
    {"close", kCapWinWrite, kCallerPage | kCallerWorker},
    {"show", kCapWinWrite, kCallerPage | kCallerWorker},
    {"hide", kCapWinWrite, kCallerPage | kCallerWorker},
    {"move", kCapWinWrite, kCallerPage | kCallerWorker},
    {"drag", kCapWinWrite, kCallerPage | kCallerWorker},
    {"bounds", kCapWinRead, kCallerPage | kCallerWorker},
    {"boundsSet", kCapWinWrite, kCallerPage | kCallerWorker},
    {"ignoreMouse", kCapWinShape, kCallerPage | kCallerWorker},
    {"shapeSet", kCapWinShape, kCallerPage | kCallerWorker},
    {"on", kCapWinRead, kCallerPage | kCallerWorker},
    {"off", kCapWinRead, kCallerPage | kCallerWorker},
    // A worker has no window of its own: `self` belongs to a page.
    {"self", kCapWinRead, kCallerPage},
};

// The exports of `web0:app` (1603). The startup script keeps the calls of
// 1606; a page and a worker read the constants alone.
constexpr BuiltinExport kAppExportLi[] = {
    {"arg_li", 0, kCallerMain | kCallerPage | kCallerWorker},
    {"app_dir", 0, kCallerMain | kCallerPage | kCallerWorker},
    {"exe_dir", 0, kCallerMain | kCallerPage | kCallerWorker},
    {"name", 0, kCallerMain | kCallerPage | kCallerWorker},
    {"version", 0, kCallerMain | kCallerPage | kCallerWorker},
    // The calls of the startup script: a page never reaches the modules or
    // the policy.
    {"loadPlugin", 0, kCallerMain},
    {"allow", 0, kCallerMain},
};

constexpr BuiltinModule kBuiltinModuleLi[] = {
    {"window", BuiltinModuleId::kWindow,
     static_cast<uint32_t>(BuiltinPlatform::kDesktop), kWindowExportLi},
    {"app", BuiltinModuleId::kApp,
     static_cast<uint32_t>(BuiltinPlatform::kDesktop) |
         static_cast<uint32_t>(BuiltinPlatform::kMobile),
     kAppExportLi},
};

// One grant, as the UI thread published it.
struct Grant {
  int64_t window_id = 0;
  uint32_t cap = 0;
  std::string origin;
};

base::Lock& GrantLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

std::map<std::pair<uint64_t, uint64_t>, Grant>& GrantLi() {
  static base::NoDestructor<std::map<std::pair<uint64_t, uint64_t>, Grant>>
      grant_li;
  return *grant_li;
}

// The name of a module, where the export list has one. The names of the table
// are identifiers: they are written as `export const <name>`.
bool IsExportName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  const auto start = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           c == '$';
  };
  return start(name.front()) &&
         std::all_of(name.begin() + 1, name.end(), [&](char c) {
           return start(c) || (c >= '0' && c <= '9');
         });
}

}  // namespace

BuiltinPlatform BuiltinPlatformOfBuild() {
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_IOS)
  return BuiltinPlatform::kMobile;
#else
  return BuiltinPlatform::kDesktop;
#endif
}

base::span<const BuiltinModule> BuiltinModuleLi() {
  return kBuiltinModuleLi;
}

const BuiltinModule* FindBuiltin(std::string_view name) {
  return FindBuiltin(name, BuiltinPlatformOfBuild());
}

const BuiltinModule* FindBuiltin(std::string_view name,
                                 BuiltinPlatform platform) {
  for (const BuiltinModule& module : kBuiltinModuleLi) {
    if (module.name == name && IsBuiltinAvailable(module, platform)) {
      return &module;
    }
  }
  return nullptr;
}

bool IsBuiltinName(std::string_view name) {
  return std::any_of(std::begin(kBuiltinModuleLi), std::end(kBuiltinModuleLi),
                     [name](const BuiltinModule& module) {
                       return module.name == name;
                     });
}

std::string BuiltinNameOfUrl(std::string_view url) {
  constexpr std::string_view kScheme = "web0:";
  constexpr size_t kMaxNameLen = 64;
  if (!url.starts_with(kScheme)) {
    return std::string();
  }
  std::string_view rest = url.substr(kScheme.size());
  if (rest.starts_with("//")) {
    rest.remove_prefix(2);
  }
  while (!rest.empty() && rest.front() == '/') {
    rest.remove_prefix(1);
  }
  const size_t slash = rest.find('/');
  const std::string_view name = rest.substr(0, slash);
  // A slash past the name is a path, and no module of the client has one; a
  // single trailing slash names the module all the same.
  if (slash != std::string_view::npos && !rest.substr(slash + 1).empty()) {
    return std::string();
  }
  if (name.empty() || name.size() > kMaxNameLen) {
    return std::string();
  }
  return std::string(name);
}

bool IsBuiltinAvailable(const BuiltinModule& module,
                        BuiltinPlatform platform) {
  return (module.platform & static_cast<uint32_t>(platform)) != 0;
}

std::vector<const BuiltinExport*> CropBuiltin(const BuiltinModule& module,
                                              uint32_t caller,
                                              uint32_t grant,
                                              BuiltinPlatform platform) {
  std::vector<const BuiltinExport*> export_li;
  if (!IsBuiltinAvailable(module, platform)) {
    return export_li;
  }
  export_li.reserve(module.export_li.size());
  for (const BuiltinExport& entry : module.export_li) {
    if ((entry.caller & caller) == 0) {
      continue;
    }
    if (entry.cap != 0 && (grant & entry.cap) != entry.cap) {
      continue;
    }
    export_li.push_back(&entry);
  }
  return export_li;
}

std::string BuiltinSource(const BuiltinModule& module,
                          uint32_t caller,
                          uint32_t grant,
                          BuiltinPlatform platform) {
  if (!IsBuiltinAvailable(module, platform)) {
    return std::string();
  }
  const std::vector<const BuiltinExport*> export_li =
      CropBuiltin(module, caller, grant, platform);
  // The source is either a whole module or nothing: an export that is not an
  // identifier would make a partial module, which a page would import as if
  // the name were never there.
  for (const BuiltinExport* entry : export_li) {
    if (!IsExportName(entry->name)) {
      return std::string();
    }
  }
  // `__web0Bind` crops the object with the same grant: the source names what
  // the caller may see, and a direct call sees no more.
  std::string source = "const __web0_m = __web0Bind(\"";
  source.append(module.name);
  source.append("\");\n");
  for (const BuiltinExport* entry : export_li) {
    source.append("export const ");
    source.append(entry->name);
    source.append(" = __web0_m.");
    source.append(entry->name);
    source.append(";\n");
  }
  source.append("export {};\n");
  return source;
}

void GrantPublish(uint64_t token_hi,
                  uint64_t token_lo,
                  int64_t window_id,
                  uint32_t grant,
                  std::string_view origin) {
  Grant entry;
  entry.window_id = window_id;
  entry.cap = grant;
  entry.origin.assign(origin.data(), origin.size());
  base::AutoLock lock(GrantLock());
  GrantLi().insert_or_assign({token_hi, token_lo}, std::move(entry));
}

void GrantClear(uint64_t token_hi, uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  GrantLi().erase({token_hi, token_lo});
}

void GrantClearWindow(int64_t window_id) {
  base::AutoLock lock(GrantLock());
  std::erase_if(GrantLi(), [window_id](const auto& item) {
    return item.second.window_id == window_id;
  });
}

void GrantReset() {
  base::AutoLock lock(GrantLock());
  GrantLi().clear();
}

std::optional<uint32_t> GrantOfToken(uint64_t token_hi, uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  const auto at = GrantLi().find({token_hi, token_lo});
  if (at == GrantLi().end()) {
    return std::nullopt;
  }
  return at->second.cap;
}

std::optional<uint32_t> GrantOfOrigin(std::string_view origin) {
  if (origin.empty()) {
    // An opaque document (a web window, a data: page) has no origin a worker
    // could speak for.
    return std::nullopt;
  }
  base::AutoLock lock(GrantLock());
  // One window of the origin, with one grant: a second window, or another
  // grant of the same window (a stale token), is no answer, and the caller
  // gets no capability at all.
  const Grant* found = nullptr;
  for (const auto& [token, entry] : GrantLi()) {
    if (entry.origin != origin) {
      continue;
    }
    if (found &&
        (found->window_id != entry.window_id || found->cap != entry.cap)) {
      return std::nullopt;
    }
    if (!found) {
      found = &entry;
    }
  }
  if (!found) {
    return std::nullopt;
  }
  return found->cap;
}

}  // namespace web0
