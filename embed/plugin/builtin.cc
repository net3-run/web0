#include "web0/plugin/builtin.h"

#include <algorithm>
#include <string>
#include <string_view>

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
    // The directories of the OS application (2006): `dir` computes one from
    // the name of the client, and never creates it. The kinds are numbers,
    // as the constants of `web0:window` are (1303). The main script alone:
    // the directories of the application are the script's own, and a page
    // has no use for where the OS keeps them.
    {"dir", "", kCallerMain},
    {"DATA", "", kCallerMain},
    {"CACHE", "", kCallerMain},
    {"CONFIG", "", kCallerMain},
    {"TEMP", "", kCallerMain},
};

// The value of a kind of the standard directories (2006), by its name. The
// table of the module carries the names; this one carries the numbers.
constexpr BuiltinConstant kAppDirKindLi[] = {
    {"DATA", static_cast<int32_t>(AppDirKind::kData)},
    {"CACHE", static_cast<int32_t>(AppDirKind::kCache)},
    {"CONFIG", static_cast<int32_t>(AppDirKind::kConfig)},
    {"TEMP", static_cast<int32_t>(AppDirKind::kTemp)},
};

constexpr bool DirKindsMatchExports() {
  for (const BuiltinConstant& kind : kAppDirKindLi) {
    size_t count = 0;
    const BuiltinExport* found = nullptr;
    for (const BuiltinExport& entry : kAppExportLi) {
      if (kind.name == entry.name) {
        ++count;
        found = &entry;
      }
    }
    if (count != 1 || !found || found->cap[0] != '\0' ||
        found->caller != kCallerMain) {
      return false;
    }
  }
  return true;
}
static_assert(DirKindsMatchExports());

constexpr BuiltinModule kBuiltinModuleLi[] = {
    {"window", BuiltinModuleId::kWindow,
     static_cast<uint32_t>(BuiltinPlatform::kDesktop), kWindowExportLi},
    {"app", BuiltinModuleId::kApp, kBuiltinPlatformAll, kAppExportLi},
};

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

const BuiltinConstant* FindAppDirKind(int32_t value) {
  for (const BuiltinConstant& entry : kAppDirKindLi) {
    if (entry.value == value) {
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

}  // namespace web0
