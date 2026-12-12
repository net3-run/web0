#include "web0/client/cap.h"

namespace web0 {

CapSet AllCap() {
  return web0_cap_all();
}

CapSet AppPageCap() {
  return web0_cap_app_page();
}

std::optional<CapSet> CapOfName(std::string_view name) {
  const int32_t bit =
      web0_cap_of_name(web0_cap_text_t{name.data(), name.size()});
  if (bit < 0) {
    return std::nullopt;
  }
  return static_cast<CapSet>(bit);
}

const CapTable& CapOfNames() {
  // The table of the vocabulary is a static of the build: one lookup of each
  // name, on the first call.
  static const CapTable table = {
      CapOfName("win:read"), CapOfName("win:write"), CapOfName("win:shape"),
      CapOfName("win:create"), CapOfName("win:others")};
  return table;
}

bool ParseCapLi(const std::vector<std::string>& name_li,
                CapSet* cap,
                std::string* error) {
  CapSet set = kNoCap;
  for (const std::string& name : name_li) {
    const std::optional<CapSet> bit = CapOfName(name);
    if (!bit) {
      if (error) {
        *error = "there is no capability named '" + name + "'";
      }
      return false;
    }
    set |= *bit;
  }
  *cap = set;
  return true;
}

bool IsSubsetOf(CapSet sub, CapSet super_set) {
  return web0_cap_subset(sub, super_set);
}

std::string CapNameLi(CapSet set) {
  // A walk over the bits that are there: one pass, and no magic bound. The
  // names still come in the order of the bits, which is the order of the
  // vocabulary.
  std::string text;
  for (uint32_t bits = set; bits != 0; bits &= bits - 1) {
    const uint32_t bit = bits & (0u - bits);
    const web0_cap_text_t name = web0_cap_name(bit);
    if (!name.at) {
      continue;
    }
    if (!text.empty()) {
      text.push_back(' ');
    }
    text.append(name.at, name.len);
  }
  return text;
}

}  // namespace web0
