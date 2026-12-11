// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "web0/plugin/test_policy.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/no_destructor.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "web0/client/cap.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"

// The stand-ins the V8 host test links for the answers the client gives the
// plugin context (0310). The signatures are the ones of the client headers,
// which the includes above pin down.

namespace web0 {

// The origin of the test may import every loaded plugin; nobody else may.
bool IsModuleAllowed(const url::Origin& origin,
                     std::string_view /* module */,
                     bool /* fenced */) {
  return origin.Serialize() == "app://localhost";
}

// The origin of the test is the one trusted source of the process.
bool IsTrustedOrigin(const url::Origin& origin) {
  return origin.Serialize() == "app://localhost";
}

// The capability vocabulary of the test: the test binds no builtin module, so
// the sets below stand for the whole and for the page default, and a name the
// page asks for is refused, as an unknown name is.
CapSet AllCap() {
  return 0xffffffffu;
}

CapSet AppPageCap() {
  return kNoCap;
}

bool ParseCapLi(const std::vector<std::string>& name_li,
                CapSet* cap,
                std::string* error) {
  if (name_li.empty()) {
    *cap = kNoCap;
    return true;
  }
  *error = "the test hands no capability names out";
  return false;
}

// The config of the test: no startup script, no arguments, no site, and the
// window options as they came.
const Config& GetConfig() {
  static const base::NoDestructor<const Config> config;
  return *config;
}

std::string ClientName() {
  return "web0_v8_test";
}

std::string AppDir() {
  return std::string();
}

std::string ExeDir() {
  return std::string();
}

std::string ClientVersion() {
  return "0";
}

}  // namespace web0
