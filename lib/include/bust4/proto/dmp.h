// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// DMP register access (spec chapter 4): op/run flags, message fields, request builders.
//   request  <dev> <reg> <op> <offset> <length> [data]     reply  <dev> <reg> <run> <end> <status> [data]
#include "bust4/link/frame.h"

namespace bust4::proto {

using link::Bytes;
using link::View;

// op/run flag bits, spec 4.2
constexpr uint8_t F_FIN = 0x01, F_ACK = 0x08, F_GET = 0x10, F_SET = 0x20, F_EVT = 0x40, F_REQ = 0x80;
constexpr uint8_t OP_GET = 0x99, OP_SET = 0xA9, OP_INFO = 0x89;

inline bool is_dmp(const View &v) { return v.proto() == link::DMP && v.msg_len() >= 5; }
// The fields below need is_dmp(v).
inline uint8_t dev(const View &v) { return v.f[9]; }
inline uint8_t reg(const View &v) { return v.f[10]; }
inline uint8_t op(const View &v) { return v.f[11]; }      // op of a request, run of a reply
inline uint8_t off(const View &v) { return v.f[12]; }     // offset of a request, end of a reply
inline uint8_t status(const View &v) { return v.f[13]; }  // replies; the length byte of a request
inline const uint8_t *data(const View &v) { return v.f + 14; }
inline size_t data_len(const View &v) { return v.msg_len() - 5; }
inline bool is_request(const View &v) { return op(v) & F_REQ; }

// Request messages (MSG only; frame them with link::make_frame). off is the page offset of a paged read.
inline Bytes dmp_request(uint8_t dev, uint8_t reg, uint8_t op, uint8_t off, const Bytes &data) {
  Bytes m{dev, reg, op, off, uint8_t(data.size())};
  m.insert(m.end(), data.begin(), data.end());
  return m;
}
inline Bytes dmp_get(uint8_t dev, uint8_t reg, uint8_t off = 0, const Bytes &data = {}) {
  return dmp_request(dev, reg, OP_GET, off, data);
}
inline Bytes dmp_set(uint8_t dev, uint8_t reg, const Bytes &value) { return dmp_request(dev, reg, OP_SET, 0, value); }
inline Bytes dmp_info(uint8_t dev, uint8_t reg) { return dmp_request(dev, reg, OP_INFO, 0, {}); }
// Indexed registers, spec 4.4: GET carries <idx> 00 00, SET carries <idx> <value>.
inline Bytes dmp_get_index(uint8_t dev, uint8_t reg, uint8_t idx) { return dmp_get(dev, reg, 0, {idx, 0, 0}); }
inline Bytes dmp_set_index(uint8_t dev, uint8_t reg, uint8_t idx, const Bytes &value) {
  Bytes d{idx};
  d.insert(d.end(), value.begin(), value.end());
  return dmp_set(dev, reg, d);
}

// The data of a 04/0F SET (spec 5.2): 6 bytes, byte 0 and the mode byte 00, leaf 1 0-1000, leaf 2 0-1000 or FFFF (both
// big-endian). Whether the unit has one leaf (leaf 2 must be FFFF) is the unit's, known only from its GET.
inline bool goto_data_ok(const uint8_t *d, size_t n) {
  if (n != 6 || d[0] != 0 || d[1] != 0) return false;
  const uint32_t leaf1 = uint32_t(d[2]) << 8 | d[3], leaf2 = uint32_t(d[4]) << 8 | d[5];
  return leaf1 <= 1000 && (leaf2 <= 1000 || leaf2 == 0xFFFF);
}

// 04/01 byte 1 as HO7124 sets it (spec 8.1). Bits 0-4 are UNKNOWN on other products: apply this only when the caller
// knows the product.
struct Ho7124Flags {
  bool positions_valid, no_search, parameters_ok;  // bits 1, 3, 4
};
inline Ho7124Flags ho7124_status_flags(uint8_t b) { return {bool(b & 0x02), bool(b & 0x08), bool(b & 0x10)}; }

}  // namespace bust4::proto
