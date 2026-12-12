#ifndef WEB0_CLIENT_POLICY_H_
#define WEB0_CLIENT_POLICY_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "url/origin.h"
#include "web0/include/web0_policy.h"

namespace blink {
enum class PermissionType;
}  // namespace blink

namespace web0 {

// One rule before the engine compiles it: whose page, and what the page may
// do there. The startup script's `allow` of `web0:app` makes them (1602).
struct PolicyRule {
  std::string origin;
  std::vector<std::string> allow_li;
};

// The policy of the process: the rules the startup script declared, compiled
// once by the engine in Rust (0206). From then on it only answers.
class Policy {
 public:
  // Compiles `rule_li`. Nothing where a rule is wrong, and `error` says
  // which one and what is the matter with it.
  static std::unique_ptr<Policy> Build(const std::vector<PolicyRule>& rule_li,
                                       std::string* error);

  Policy(const Policy&) = delete;
  Policy& operator=(const Policy&) = delete;
  ~Policy();

  // Whether the page of `origin` may have what `name` names, as the config
  // writes it: a permission, or `plugin:<module>`. A frame in a fenced frame
  // gets nothing.
  bool Allows(const url::Origin& origin,
              bool fenced,
              std::string_view name) const;

  // Whether a rule is about the page of `origin`: a page of that origin may
  // enter an application window. A rule with no name is a page with a window
  // and nothing more.
  bool Trusted(const url::Origin& origin) const;

 private:
  explicit Policy(web0_policy_t* raw);

  web0_policy_t* raw_;
};

// The name of a permission as the config writes it. Empty for the bound of
// the enum, which names none.
std::string_view NameOf(blink::PermissionType type);

// Whether the policy of the config lets the page of `origin` have the
// permission. False where there is no policy: the config is wrong. A config
// with no policy has one that allows nothing, as one with a rule that names
// no permission.
bool IsAllowed(const url::Origin& origin,
               blink::PermissionType type,
               bool fenced = false);

// Whether the policy of the config lets the page of `origin` import the
// binary module `module`. A frame in a fenced frame gets nothing, as for a
// permission.
bool IsModuleAllowed(const url::Origin& origin,
                     std::string_view module,
                     bool fenced = false);

}  // namespace web0

#endif  // WEB0_CLIENT_POLICY_H_
