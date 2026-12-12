#include "web0/client/policy.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "web0/client/config.h"
#include "web0/include/web0_policy.h"

namespace web0 {

namespace {

// What the engine says of a rule that is wrong. A longer reason is cut.
constexpr size_t kErrorLen = 512;

// What tells a module from a permission in a name, as the engine spells it.
constexpr std::string_view kModule = "plugin:";

}  // namespace

std::string_view NameOf(blink::PermissionType type) {
  // The Permissions API names the permissions it has. The rest are the value
  // of the engine in the lower case, with hyphens. The engine in Rust has
  // the same names.
  switch (type) {
    case blink::PermissionType::AR:
      return "ar";
    case blink::PermissionType::AUTOMATIC_FULLSCREEN:
      return "automatic-fullscreen";
    case blink::PermissionType::BACKGROUND_FETCH:
      return "background-fetch";
    case blink::PermissionType::BACKGROUND_SYNC:
      return "background-sync";
    case blink::PermissionType::VIDEO_CAPTURE:
      return "camera";
    case blink::PermissionType::CAMERA_PAN_TILT_ZOOM:
      return "camera-pan-tilt-zoom";
    case blink::PermissionType::CAPTURED_SURFACE_CONTROL:
      return "captured-surface-control";
    case blink::PermissionType::CLIPBOARD_READ_WRITE:
      return "clipboard-read";
    case blink::PermissionType::CLIPBOARD_SANITIZED_WRITE:
      return "clipboard-write";
    case blink::PermissionType::DISPLAY_CAPTURE:
      return "display-capture";
    case blink::PermissionType::GEOLOCATION:
      return "geolocation";
    case blink::PermissionType::GEOLOCATION_APPROXIMATE:
      return "geolocation-approximate";
    case blink::PermissionType::HAND_TRACKING:
      return "hand-tracking";
    case blink::PermissionType::IDLE_DETECTION:
      return "idle-detection";
    case blink::PermissionType::KEYBOARD_LOCK:
      return "keyboard-lock";
    case blink::PermissionType::LOCAL_FONTS:
      return "local-fonts";
    case blink::PermissionType::LOCAL_NETWORK:
      return "local-network";
    case blink::PermissionType::LOCAL_NETWORK_ACCESS:
      return "local-network-access";
    case blink::PermissionType::LOOPBACK_NETWORK:
      return "loopback-network";
    case blink::PermissionType::AUDIO_CAPTURE:
      return "microphone";
    case blink::PermissionType::MIDI:
      return "midi";
    case blink::PermissionType::MIDI_SYSEX:
      return "midi-sysex";
    case blink::PermissionType::NFC:
      return "nfc";
    case blink::PermissionType::NOTIFICATIONS:
      return "notifications";
    case blink::PermissionType::PAYMENT_HANDLER:
      return "payment-handler";
    case blink::PermissionType::PERIODIC_BACKGROUND_SYNC:
      return "periodic-background-sync";
    case blink::PermissionType::PERSISTENT_STORAGE:
      return "persistent-storage";
    case blink::PermissionType::POINTER_LOCK:
      return "pointer-lock";
    case blink::PermissionType::PROTECTED_MEDIA_IDENTIFIER:
      return "protected-media-identifier";
    case blink::PermissionType::PUBLIC_KEY_CREDENTIALS_REMOTE_CLIENT_DATA_JSON:
      return "public-key-credentials-remote-client-data-json";
    case blink::PermissionType::WAKE_LOCK_SCREEN:
      return "screen-wake-lock";
    case blink::PermissionType::SENSORS:
      return "sensors";
    case blink::PermissionType::SMART_CARD:
      return "smart-card";
    case blink::PermissionType::SPEAKER_SELECTION:
      return "speaker-selection";
    case blink::PermissionType::STORAGE_ACCESS_GRANT:
      return "storage-access";
    case blink::PermissionType::WAKE_LOCK_SYSTEM:
      return "system-wake-lock";
    case blink::PermissionType::VR:
      return "vr";
    case blink::PermissionType::WEB_APP_INSTALLATION:
      return "web-app-installation";
    case blink::PermissionType::WEB_PRINTING:
      return "web-printing";
    case blink::PermissionType::WINDOW_MANAGEMENT:
      return "window-management";
    // The bound of the enum names no permission.
    case blink::PermissionType::NUM:
      break;
  }
  return std::string_view();
}

// static
std::unique_ptr<Policy> Policy::Build(const std::vector<PolicyRule>& rule_li,
                                      std::string* error) {
  // The engine takes C strings: a list of them for each rule, ending with
  // null. The lists are made first and all at once, so that the pointers
  // into them stay where they are.
  std::vector<std::vector<const char*>> name_list_li;
  std::vector<web0_policy_rule_t> raw_rule_li;
  name_list_li.reserve(rule_li.size());
  raw_rule_li.reserve(rule_li.size());
  for (const PolicyRule& rule : rule_li) {
    std::vector<const char*>& name_list = name_list_li.emplace_back();
    name_list.reserve(rule.allow_li.size() + 1);
    for (const std::string& name : rule.allow_li) {
      name_list.push_back(name.c_str());
    }
    name_list.push_back(nullptr);
    raw_rule_li.push_back({rule.origin.c_str(), name_list.data()});
  }
  std::array<char, kErrorLen> text = {};
  web0_policy_t* raw = web0_policy_new(raw_rule_li.data(), raw_rule_li.size(),
                                       text.data(), text.size());
  if (!raw) {
    if (error) {
      *error = text.data();
    }
    return nullptr;
  }
  return std::unique_ptr<Policy>(new Policy(raw));
}

Policy::Policy(web0_policy_t* raw) : raw_(raw) {}

Policy::~Policy() {
  web0_policy_free(raw_);
}

bool Policy::Allows(const url::Origin& origin,
                    bool fenced,
                    std::string_view name) const {
  // The parts of the origin as the engine of URLs has them: it reports the
  // default port of a scheme where the page left the port out, and no port
  // as 0. The engine makes no difference between the two.
  const web0_policy_site_t site{
      web0_policy_text_t{origin.scheme().data(), origin.scheme().size()},
      web0_policy_text_t{origin.host().data(), origin.host().size()},
      origin.port(),
      origin.opaque(),
      fenced,
  };
  return web0_policy_allows(raw_, &site,
                            web0_policy_text_t{name.data(), name.size()});
}

bool Policy::Trusted(const url::Origin& origin) const {
  const web0_policy_site_t site{
      web0_policy_text_t{origin.scheme().data(), origin.scheme().size()},
      web0_policy_text_t{origin.host().data(), origin.host().size()},
      origin.port(),
      origin.opaque(),
      false,
  };
  return web0_policy_trusted(raw_, &site);
}

bool IsAllowed(const url::Origin& origin,
               blink::PermissionType type,
               bool fenced) {
  // No policy where the config has none or is wrong: nothing is allowed.
  // Neither for a type that names no permission: the bound of the enum, and
  // nothing else.
  const std::shared_ptr<const Policy> policy = PolicySnapshot();
  const std::string_view name = NameOf(type);
  return policy && !name.empty() && policy->Allows(origin, fenced, name);
}

bool IsModuleAllowed(const url::Origin& origin,
                     std::string_view module,
                     bool fenced) {
  const std::shared_ptr<const Policy> policy = PolicySnapshot();
  return policy && policy->Allows(origin, fenced,
                                  std::string(kModule) + std::string(module));
}

}  // namespace web0
