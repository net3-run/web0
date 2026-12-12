#ifndef WEB0_CLIENT_WINDOW_KIND_H_
#define WEB0_CLIENT_WINDOW_KIND_H_

#include <cstdint>
#include <optional>
#include <string_view>

#include "base/containers/span.h"
#include "web0/include/web0_plugin.h"

// The one table of the kind of a window (1602, 1301): what a window may show,
// where its navigation may go, and the number and the name the ABI and the
// module carry for each. The events of a window are in `event_kind.h`.
namespace web0 {

// What a window may show. An application window loads what the app ships and
// may have a privileged shape; a web window loads any URL and is always
// ordinary (1301, 1602).
enum class WindowTrust {
  kApp,
  kWeb,
};

struct WindowTrustEntry {
  const char* name;
  int32_t abi;
  WindowTrust trust;
};

inline constexpr WindowTrustEntry kWindowTrustLi[] = {
    {"app", WEB0_PL_TRUST_APP, WindowTrust::kApp},
    {"web", WEB0_PL_TRUST_WEB, WindowTrust::kWeb},
};

inline base::span<const WindowTrustEntry> WindowTrustLi() {
  return kWindowTrustLi;
}

inline std::optional<WindowTrust> TrustOfAbi(int32_t abi) {
  for (const WindowTrustEntry& entry : kWindowTrustLi) {
    if (entry.abi == abi) {
      return entry.trust;
    }
  }
  return std::nullopt;
}

inline std::optional<WindowTrust> TrustOfName(std::string_view name) {
  for (const WindowTrustEntry& entry : kWindowTrustLi) {
    if (name == entry.name) {
      return entry.trust;
    }
  }
  return std::nullopt;
}

inline int32_t AbiOfTrust(WindowTrust trust) {
  for (const WindowTrustEntry& entry : kWindowTrustLi) {
    if (entry.trust == trust) {
      return entry.abi;
    }
  }
  return WEB0_PL_TRUST_APP;
}

inline const char* TrustName(WindowTrust trust) {
  for (const WindowTrustEntry& entry : kWindowTrustLi) {
    if (entry.trust == trust) {
      return entry.name;
    }
  }
  return "";
}

// Where a top level navigation of an application window may go when it
// leaves the trusted origins: to the browser of the system, nowhere, or
// through. A web window has no say here: it loads any URL by definition.
enum class NavPolicy {
  kExternal,
  kDeny,
  kAllow,
};

struct NavPolicyEntry {
  const char* name;
  int32_t abi;
  NavPolicy nav;
};

inline constexpr NavPolicyEntry kNavPolicyLi[] = {
    {"external", WEB0_PL_NAV_EXTERNAL, NavPolicy::kExternal},
    {"deny", WEB0_PL_NAV_DENY, NavPolicy::kDeny},
    {"allow", WEB0_PL_NAV_ALLOW, NavPolicy::kAllow},
};

inline base::span<const NavPolicyEntry> NavPolicyLi() {
  return kNavPolicyLi;
}

inline std::optional<NavPolicy> NavOfAbi(int32_t abi) {
  for (const NavPolicyEntry& entry : kNavPolicyLi) {
    if (entry.abi == abi) {
      return entry.nav;
    }
  }
  return std::nullopt;
}

inline std::optional<NavPolicy> NavOfName(std::string_view name) {
  for (const NavPolicyEntry& entry : kNavPolicyLi) {
    if (name == entry.name) {
      return entry.nav;
    }
  }
  return std::nullopt;
}

inline int32_t AbiOfNav(NavPolicy nav) {
  for (const NavPolicyEntry& entry : kNavPolicyLi) {
    if (entry.nav == nav) {
      return entry.abi;
    }
  }
  return WEB0_PL_NAV_EXTERNAL;
}

inline const char* NavName(NavPolicy nav) {
  for (const NavPolicyEntry& entry : kNavPolicyLi) {
    if (entry.nav == nav) {
      return entry.name;
    }
  }
  return "";
}

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_KIND_H_
