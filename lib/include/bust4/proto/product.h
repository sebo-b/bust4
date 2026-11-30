// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Product recognition from a control unit's identity strings (spec 5.1).
#include <cstdint>
#include <string>

namespace bust4::proto {

enum class Product : uint8_t { OTHER, HO7124, HO7124_OLDER_FIRMWARE, SPOP7124 };

// A control unit (00/04 = 04) from its hardware version (00/0A) and firmware version (00/0B), as spec 5.1's table says:
// the hardware version without regard to case, "Starts with" where the table says so, exact strings otherwise.
Product classify_product(const std::string &hw, const std::string &fw);
// The API's word for it: "ho7124", "ho7124_old", "spop7124", "other".
const char *product_name(Product p);
// A display name for the page (the API's English source for it): "HO7124", "HO7124 (older firmware)", ...
const char *product_label(Product p);

}  // namespace bust4::proto
