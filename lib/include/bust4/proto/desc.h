// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// INFO descriptors and value formatting (spec 4.5):
//   size type unit flags [idx_count if flags&80] then either  count item...  (flags&40; unit 08: NUL-terminated strings)
//                                                   or  min max step (size bytes each) [scale u16 if flags&30]
// flags: 80 indexed per leaf, 40 list, low bits index width or block size (1 on every known unit).
//   In a list: 20 set = the wire value is the item, 20 clear = the wire value is its position in the list.
//   In a range: 10 divide by scale, 20 multiply by scale.
// Sizes, ranges and units differ per product: read them, never assume.
#include <string>
#include <vector>
#include "bust4/link/frame.h"

namespace bust4::proto {

using link::Bytes;

enum class Kind : uint8_t { RAW, RANGE, LIST, TEXT, TRIGGER, DIAG };

struct Desc {
  bool ok{false};
  uint8_t size{0}, type{0}, unit{0}, flags{0}, idx_count{0};
  Kind kind{Kind::RAW};
  Bytes items;  // LIST values
  uint32_t min{0}, max{0}, step{0};
  uint16_t scale{0};
  bool has_range{false};
  bool read_only{false};  // a format we can show but must not write
  Bytes extra;  // DIAG: the bytes after the flags, as they are (spec 8.4, 8.5 do not give their layout)
  std::vector<std::string> labels;  // unit 08 lists: the unit's own text, one per item (printable ASCII, other bytes as \xHH)
  bool by_index() const { return kind == Kind::LIST && !(flags & 0x20); }
};

Desc parse_desc(const uint8_t *b, size_t n);

inline uint32_t be_value(const uint8_t *b, size_t n) {
  uint32_t v = 0;
  for (size_t i = 0; i < n && i < 4; i++) v = v << 8 | b[i];
  return v;
}

// Type 25 (virtual position): shown as raw / 04/10, written raw (spec 4.5). With no usable ratio: raw, and no unit
// that would lie.
void apply_ratio(Desc &d, uint32_t ratio);
// Text of the list item at this position, in d.items.
std::string list_text(const Desc &d, size_t pos);
// nullptr if v may be sent, else why not. The CU does not range-check indexed 1-byte values (spec 4.4).
const char *validate(const Desc &d, uint32_t v);
std::string format_value(const Desc &d, const uint8_t *b, size_t n);
std::string ascii_or_hex(const uint8_t *b, size_t n);

}  // namespace bust4::proto
