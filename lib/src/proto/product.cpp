// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/proto/product.h"

namespace bust4::proto {

namespace {
// ASCII case folding only: the identity strings are ASCII (spec 5.1).
bool same(const std::string &a, const char *b) {
  size_t n = 0;
  for (; n < a.size() && b[n]; n++) {
    char x = a[n], y = b[n];
    if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
    if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
    if (x != y) return false;
  }
  return n == a.size() && !b[n];
}
}  // namespace

// Hardware and firmware strings: spec 5.1
Product classify_product(const std::string &hw, const std::string &fw) {
  const bool current = same(hw, "625D2a");
  const bool older = same(hw, "625ar00") || same(hw, "625ar01");
  if (current && fw.rfind("CMA", 0) == 0) return Product::HO7124;
  const bool old_fw = fw == "CM06" || fw == "CM08" || fw == "CM12" || fw == "CM13";
  if (older && old_fw) return Product::HO7124_OLDER_FIRMWARE;
  if (older && fw == "CM09D") return Product::SPOP7124;
  return Product::OTHER;
}

const char *product_label(Product p) {
  switch (p) {
    case Product::HO7124: return "HO7124";
    case Product::HO7124_OLDER_FIRMWARE: return "HO7124 (older firmware)";
    case Product::SPOP7124: return "SPOP7124";
    case Product::OTHER: break;
  }
  return "Other";
}

const char *product_name(Product p) {
  switch (p) {
    case Product::HO7124: return "ho7124";
    case Product::HO7124_OLDER_FIRMWARE: return "ho7124_old";
    case Product::SPOP7124: return "spop7124";
    case Product::OTHER: break;
  }
  return "other";
}

}  // namespace bust4::proto
