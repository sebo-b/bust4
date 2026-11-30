// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Receiver remote-memory slot records, 8 and 10 bytes (spec 6.3).
#include "bust4/link/frame.h"

namespace bust4::proto {

using link::Bytes;

struct Remote {
  uint32_t serial{0};
  uint8_t key{0};  // 0 = Mode I whole remote, 1/2/4 = channel 1/2/3 in Mode II
  uint16_t counter{0};
  uint8_t cmd{0};  // Mode II command number
  uint8_t protocol{0}, model{0};  // 10-byte records only
  uint8_t len{8};  // 8 or 10
  // The record as read: bits not modelled above (byte 3 low nibble, byte 6 low nibble, byte 7) go back unchanged.
  uint8_t raw[10]{};
};

// FF x8 is a deleted slot (spec 6.3); 00 x8 is left behind when a Mode I write to FFFF replaces a remote's other
// slots (spec 9.5).
// A 10-byte record is empty when bytes 8 and 9 are both FF.
inline bool slot_empty(const uint8_t *r, size_t n) {
  if (!n) return false;  // nothing read is no proof the slot is empty
  if (n >= 10 && r[8] == 0xFF && r[9] == 0xFF) return true;
  if (r[0] != 0xFF && r[0] != 0x00) return false;
  for (size_t i = 1; i < n; i++)
    if (r[i] != r[0]) return false;
  return true;
}
// False unless n is 8 or 10.
inline bool parse_record(const uint8_t *r, size_t n, Remote &m) {
  if (n != 8 && n != 10) return false;
  m = Remote{};
  m.len = uint8_t(n);
  memcpy(m.raw, r, n);
  m.serial = uint32_t(r[0]) | uint32_t(r[1]) << 8 | uint32_t(r[2]) << 16;
  m.key = r[3] >> 4;
  m.counter = uint16_t(r[4] | r[5] << 8);
  m.cmd = r[6] >> 4;
  if (n == 10) {
    m.protocol = r[8];
    m.model = r[9];
  }
  return true;
}
// m.len bytes (8 or 10): the modelled fields over m.raw.
inline Bytes make_record(const Remote &m) {
  Bytes b(m.raw, m.raw + (m.len == 10 ? 10 : 8));
  b[0] = uint8_t(m.serial);
  b[1] = uint8_t(m.serial >> 8);
  b[2] = uint8_t(m.serial >> 16);
  b[3] = uint8_t(m.key << 4 | (b[3] & 0x0F));
  b[4] = uint8_t(m.counter);
  b[5] = uint8_t(m.counter >> 8);
  b[6] = uint8_t(m.cmd << 4 | (b[6] & 0x0F));
  if (b.size() == 10) {
    b[8] = m.protocol;
    b[9] = m.model;
  }
  return b;
}

}  // namespace bust4::proto
