// The modules the client brings: `web0:window` and `web0:app` (1603).
//
// A builtin module is not a plugin: it is a table of exports the client itself
// serves, in the browser (the source a page imports) and in the renderer (the
// object `__web0Bind` answers). The table lives here, without V8 and without
// Blink, so the same rules decide what a module exports, what a grant crops,
// and what the client writes as the source of a page module.
//
// Every export names the capability a caller needs to see it, and the contexts
// it belongs to: the startup script, the main world of a trusted page, or a
// worker of the app. A caller that does not hold the capability never sees the
// name; `__web0Bind` crops the object with the same mask, so calling it
// directly is no way around the source.

#ifndef WEB0_PLUGIN_BUILTIN_H_
#define WEB0_PLUGIN_BUILTIN_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"

#include "web0/include/web0_plugin.h"
#include "web0/plugin/cap.h"

namespace web0 {

// The bits of a caller kind, as the table names them.
inline constexpr uint32_t kCallerMain = 1u << 0;
inline constexpr uint32_t kCallerPage = 1u << 1;
inline constexpr uint32_t kCallerWorker = 1u << 2;

// The platforms a module or an export is served on. `window` is a desktop
// module: a mobile build has no windows of the client.
enum class BuiltinPlatform : uint32_t {
  kDesktop = 1u << 0,
  kMobile = 1u << 1,
};

// Both platforms: the bits of a table entry served everywhere its module is.
inline constexpr uint32_t kBuiltinPlatformAll =
    static_cast<uint32_t>(BuiltinPlatform::kDesktop) |
    static_cast<uint32_t>(BuiltinPlatform::kMobile);

// The platform of this build.
BuiltinPlatform BuiltinPlatformOfBuild();

enum class BuiltinModuleId : uint32_t {
  kWindow,
  kApp,
};

// The bit of a capability no caller holds, for a table entry whose name the
// vocabulary dropped: the export is never cropped in, and a typo of the table
// is no grant to everyone.
inline constexpr uint32_t kCapUnresolved = 0xffffffffu;

// One export of a builtin module: the name a page imports, the capability it
// needs (an empty name for a constant that needs none), the contexts that see
// it, and the platforms it is served on, within the ones of its module. A
// module of both platforms keeps a name of one of them. The bit of the
// capability is parsed from the Rust vocabulary on the first crop and kept
// here: the grant compares bits, never names.
struct BuiltinExport {
  std::string_view name;
  const char* cap = "";
  uint32_t caller = kCallerMain;
  uint32_t platform = kBuiltinPlatformAll;

  uint32_t CapBit() const {
    if (!cap || cap[0] == '\0') {
      return 0;
    }
    uint32_t bit = cap_bit.load(std::memory_order_relaxed);
    if (bit == kCapUnresolved) {
      bit = CapOfName(cap).value_or(kCapUnresolved);
      cap_bit.store(bit, std::memory_order_relaxed);
    }
    return bit;
  }

  // The bit of `cap`, once the vocabulary resolved it; kCapUnresolved until
  // the first crop, and for a name the vocabulary does not have.
  mutable std::atomic<uint32_t> cap_bit{kCapUnresolved};
};

// A constant of `web0:window` (1303): the name a caller imports, and the
// number the ABI carries for it. A constant needs no capability, so every
// context of the module sees it.
struct BuiltinConstant {
  std::string_view name;
  int32_t value;
};

// The constant of `web0:window` that `name` names, where there is one.
const BuiltinConstant* FindWindowConstant(std::string_view name);

// One module of the client: where it is available, and the exports before any
// grant crops them.
struct BuiltinModule {
  std::string_view name;
  BuiltinModuleId id = BuiltinModuleId::kApp;
  uint32_t platform = 0;
  base::span<const BuiltinExport> export_li;
};

// The modules of the client, and the ones of the platform.
base::span<const BuiltinModule> BuiltinModuleLi();
const BuiltinModule* FindBuiltin(std::string_view name);
const BuiltinModule* FindBuiltin(std::string_view name,
                                 BuiltinPlatform platform);

// Whether `name` is a module of the client. A plugin of that name is refused.
bool IsBuiltinName(std::string_view name);

// Whether `name` is one an ES module may export: an identifier of the
// language, no word of it, and not the binding a module source keeps its
// object in. The loader of a page and the loader of the startup script write
// one export per such name (1609).
bool IsExportIdentifier(std::string_view name);

// The name a `web0:` URL brings: `web0:app`, `web0:app/`, `web0://app` and
// `web0://app/` all name `app`; a path past the name names no module, and an
// empty string is returned. Both loaders parse a module name with this one
// rule.
std::string BuiltinNameOfUrl(std::string_view url);

// Whether the module is served on `platform`.
bool IsBuiltinAvailable(const BuiltinModule& module, BuiltinPlatform platform);

// The exports of `module` a caller of `caller` sees with `grant`, in the order
// of the table. A capability the grant does not hold hides the name, and an
// export kept to another platform is hidden the same way; a name of no
// capability is always there.
std::vector<const BuiltinExport*> CropBuiltin(const BuiltinModule& module,
                                              uint32_t caller,
                                              uint32_t grant,
                                              BuiltinPlatform platform);

// The ES module a page imports for `module`: a bind of the cropped object and
// one export per name. An empty string where the module is not served on the
// platform.
std::string BuiltinSource(const BuiltinModule& module,
                          uint32_t caller,
                          uint32_t grant,
                          BuiltinPlatform platform);

// The grants of the windows of the process (1603).
//
// The UI thread publishes the capability set of a window under the token of
// its main frame when the frame commits, and clears it when the frame moves or
// the window goes. The renderer reads the table at the install and at every
// bind: it never trusts a value of JS, and a missing entry is no capability.
// The table is one of the process, in the single process layout of the client,
// and every thread may read it.
void GrantPublish(uint64_t token_hi,
                  uint64_t token_lo,
                  int64_t window_id,
                  uint32_t grant,
                  std::string_view origin);
void GrantClear(uint64_t token_hi, uint64_t token_lo);
void GrantClearWindow(int64_t window_id);
// Forgets every grant, at the end of the client and in a test.
void GrantReset();

// The grant of the window whose main frame is the token, where it is there.
std::optional<uint32_t> GrantOfToken(uint64_t token_hi, uint64_t token_lo);
// The window whose main frame is the token, where the UI thread published it.
// The synchronous `self()` of a page reads it (1303).
std::optional<int64_t> GrantWindowOfToken(uint64_t token_hi,
                                          uint64_t token_lo);
// The grant of the one window whose main frame committed `origin`; no value
// where no window or more than one could be it. A worker has no token, and
// this is how it resolves the window it speaks for.
std::optional<uint32_t> GrantOfOrigin(std::string_view origin);

}  // namespace web0

#endif  // WEB0_PLUGIN_BUILTIN_H_
