// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// One-line human text for any frame. Register values use the caller's cached descriptor when it has one.
#include <functional>
#include <string>
#include "bust4/proto/desc.h"

namespace bust4::proto {

using DescLookup = std::function<const Desc *(link::Addr node, uint8_t dev, uint8_t reg)>;
// "" if the frame is not valid. hide_value: a DMP frame's data shown as (hidden), never in any form (a secret's frame);
// always so for a NEVER_SHOWN register (a key or certificate, spec 6.5).
std::string decode_frame(const uint8_t *f, size_t len, const DescLookup &lookup = nullptr, bool hide_value = false);

}  // namespace bust4::proto
