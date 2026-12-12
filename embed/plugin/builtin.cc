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
// the startup script opens a window, and reads the state of the platform
// (1303). A name of no capability is a constant the module carries, and a
// capability a grant does not hold hides the functions around it.
constexpr BuiltinExport kWindowExportLi[] = {
    {"open", "win:create", kCallerMain | kCallerPage | kCallerWorker},
    {"close", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"show", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"hide", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"move", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"drag", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"bounds", "win:read", kCallerMain | kCallerPage | kCallerWorker},
    {"boundsSet", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"shapeSet", "win:shape", kCallerMain | kCallerPage | kCallerWorker},
    {"on", "win:read", kCallerMain | kCallerPage | kCallerWorker},
    {"off", "win:read", kCallerMain | kCallerPage | kCallerWorker},
    // A worker has no window of its own: `self` belongs to a page.
    {"self", "win:read", kCallerPage},
    // The primitives of 1303. `title` reads with `win:read` and writes with
    // `win:write`, where the write of a text is refused to a caller that
    // holds the read alone. `set` is `win:write`, and its shape switches ask
    // for `win:shape` next to it, where it names one.
    {"title", "win:read", kCallerMain | kCallerPage | kCallerWorker},
    {"minimize", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"maximize", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"restore", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"focus", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    {"set", "win:write", kCallerMain | kCallerPage | kCallerWorker},
    // The capabilities of the platform, a frozen snapshot of them. A caller
    // that sees any function of the module sees this one.
    {"cap", "", kCallerMain | kCallerPage | kCallerWorker},
    // The constants of 1303: the presets of the shape, the kinds of a window,
    // and the ways a navigation goes. Numbers, never strings, and the same
    // numbers the ABI carries. A constant needs no capability: the value is
    // the one the module itself is about, not the window's to give.
    {"MODE_NORMAL", "", kCallerMain | kCallerPage | kCallerWorker},
    {"MODE_FRAMELESS", "", kCallerMain | kCallerPage | kCallerWorker},
    {"MODE_TRANSPARENT", "", kCallerMain | kCallerPage | kCallerWorker},
    {"MODE_TOOL", "", kCallerMain | kCallerPage | kCallerWorker},
    {"MODE_PET", "", kCallerMain | kCallerPage | kCallerWorker},
    {"MODE_FULLSCREEN", "", kCallerMain | kCallerPage | kCallerWorker},
    {"TRUST_APP", "", kCallerMain | kCallerPage | kCallerWorker},
    {"TRUST_WEB", "", kCallerMain | kCallerPage | kCallerWorker},
    {"NAV_EXTERNAL", "", kCallerMain | kCallerPage | kCallerWorker},
    {"NAV_DENY", "", kCallerMain | kCallerPage | kCallerWorker},
    {"NAV_ALLOW", "", kCallerMain | kCallerPage | kCallerWorker},
    // The message channel with the startup script (1303). A page or a worker
    // that holds `msg:host` sees both names; the startup script talks over
    // the module of the host instead, where `send` and `onHostMsg` live.
    // `off` below answers the ids of `onMsg` too.
    {"onMsg", "msg:host", kCallerPage | kCallerWorker},
    {"postHost", "msg:host", kCallerPage | kCallerWorker},
    // The other half of the channel (1303): the startup script sends to a
    // window and hears the windows that post. The pages never see these.
    {"send", "msg:host", kCallerMain},
    {"onHostMsg", "msg:host", kCallerMain},
};

// The value of a constant of `web0:window`, by its name. The table of the
// module carries the names; this one carries the numbers.
constexpr BuiltinConstant kWindowConstantLi[] = {
    {"MODE_NORMAL", WEB0_PL_MODE_NORMAL},
    {"MODE_FRAMELESS", WEB0_PL_MODE_FRAMELESS},
    {"MODE_TRANSPARENT", WEB0_PL_MODE_TRANSPARENT},
    {"MODE_TOOL", WEB0_PL_MODE_TOOL},
    {"MODE_PET", WEB0_PL_MODE_PET},
    {"MODE_FULLSCREEN", WEB0_PL_MODE_FULLSCREEN},
    {"TRUST_APP", WEB0_PL_TRUST_APP},
    {"TRUST_WEB", WEB0_PL_TRUST_WEB},
    {"NAV_EXTERNAL", WEB0_PL_NAV_EXTERNAL},
    {"NAV_DENY", WEB0_PL_NAV_DENY},
    {"NAV_ALLOW", WEB0_PL_NAV_ALLOW},
};

// The constant table and the export table name the same constants: each one
// once, with no capability, and for every kind of caller (0311).
constexpr bool ConstantsMatchExports() {
  for (const BuiltinConstant& constant : kWindowConstantLi) {
    size_t count = 0;
    const BuiltinExport* found = nullptr;
    for (const BuiltinExport& entry : kWindowExportLi) {
      if (constant.name == entry.name) {
        ++count;
        found = &entry;
      }
    }
    if (count != 1 || !found || found->cap[0] != '\0' ||
        found->caller != (kCallerMain | kCallerPage | kCallerWorker)) {
      return false;
    }
  }
  return true;
}
static_assert(ConstantsMatchExports());

// The exports of `web0:app` (1603). The startup script keeps the calls of
// 1606; a page and a worker read the constants alone.
constexpr BuiltinExport kAppExportLi[] = {
    {"arg_li", "", kCallerMain | kCallerPage | kCallerWorker},
    {"app_dir", "", kCallerMain | kCallerPage | kCallerWorker},
    {"exe_dir", "", kCallerMain | kCallerPage | kCallerWorker},
    {"name", "", kCallerMain | kCallerPage | kCallerWorker},
    {"version", "", kCallerMain | kCallerPage | kCallerWorker},
    // The lifecycle of the application (1604): keep-alive, exit and the app
    // events. The main script alone, however the grant of a window reads: a
    // page holds `app:lifecycle` in vain.
    {"keepAlive", "", kCallerMain},
    {"exit", "", kCallerMain},
    {"on", "", kCallerMain},
    {"off", "", kCallerMain},
    // The calls of the startup script: a page never reaches the modules or
    // the policy.
    {"loadPlugin", "", kCallerMain},
    {"allow", "", kCallerMain},
};

constexpr BuiltinModule kBuiltinModuleLi[] = {
    {"window", BuiltinModuleId::kWindow,
     static_cast<uint32_t>(BuiltinPlatform::kDesktop), kWindowExportLi},
    {"app", BuiltinModuleId::kApp, kBuiltinPlatformAll, kAppExportLi},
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

// Whether the platform bits of a table entry include `platform`.
bool ServesPlatform(uint32_t bits, BuiltinPlatform platform) {
  return (bits & static_cast<uint32_t>(platform)) != 0;
}

}  // namespace

bool IsExportIdentifier(std::string_view name) {
  if (name.empty() || name == "__web0_m") {
    return false;
  }
  const auto start = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           c == '$';
  };
  if (!start(name.front()) ||
      !std::all_of(name.begin() + 1, name.end(), [&](char c) {
        return start(c) || (c >= '0' && c <= '9');
      })) {
    return false;
  }
  return !std::binary_search(std::begin(kReservedLi), std::end(kReservedLi),
                             name);
}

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
  return ServesPlatform(module.platform, platform);
}

const BuiltinConstant* FindWindowConstant(std::string_view name) {
  for (const BuiltinConstant& entry : kWindowConstantLi) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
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
    if (!ServesPlatform(entry.platform, platform)) {
      continue;
    }
    if ((entry.caller & caller) == 0) {
      continue;
    }
    const uint32_t need = entry.CapBit();
    if (need != 0 && (grant & need) != need) {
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
    if (!IsExportIdentifier(entry->name)) {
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

std::optional<int64_t> GrantWindowOfToken(uint64_t token_hi,
                                          uint64_t token_lo) {
  base::AutoLock lock(GrantLock());
  const auto at = GrantLi().find({token_hi, token_lo});
  if (at == GrantLi().end()) {
    return std::nullopt;
  }
  return at->second.window_id;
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
