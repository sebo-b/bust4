// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// DEP commands and events (spec chapter 3), and the receiver's learn report (spec 6.4).
#include "bust4/proto/dmp.h"

namespace bust4::proto {

// Sender classes, MSG[0] (spec 3)
constexpr uint8_t SENDER_TOOL = 0x01, SENDER_WIFI = 0x02, SENDER_CU = 0x04, SENDER_RECEIVER = 0x0A;

// <sender> 82 <command> <validity>; senders should always use validity 64 (spec 3.1).
inline Bytes run_command(uint8_t sender, uint8_t cmd, uint8_t validity = 0x64) { return {sender, 0x82, cmd, validity}; }

// 04 02 <state> <cause> 00 00 <flash> 00, also the 6-byte form and the stand-by form 04 02 A5 00 00 00 <flash> 00 08 01 05
// (spec 3.4). Not filtered on TO: state events go to several addresses.
struct StateEvent {
  uint8_t state{0}, cause{0}, flash{0};
};
inline bool parse_state_event(const View &v, StateEvent &e) {
  if (v.proto() != link::DEP || v.msg_len() < 6 || v.msg()[0] != 0x04 || v.msg()[1] != 0x02) return false;
  const uint8_t *m = v.msg();
  size_t n = v.msg_len();
  e = StateEvent{};
  e.state = m[2];
  e.cause = m[3];
  if (n > 6) e.flash = m[6];
  return true;
}

// 04 40 <state> <position hi> <position lo> 00, position in raw counts (spec 3.5). state is 02/03 or 83/84.

// 83 and 84 in a state or movement event: state 131/132 or <command> + 80 is UNKNOWN (spec 3.4), so not a name.
inline bool state_ambiguous(uint8_t s) { return s == 0x83 || s == 0x84; }
struct MovementEvent {
  uint8_t state{0};
  uint16_t position{0};
};
inline bool parse_movement_event(const View &v, MovementEvent &e) {
  const uint8_t *m = v.msg();
  if (v.proto() != link::DEP || v.msg_len() < 6 || m[0] != 0x04 || m[1] != 0x40) return false;
  e.state = m[2];
  e.position = uint16_t(m[3] << 8 | m[4]);
  return true;
}

// Receiver key frames (spec 3.6): 0A 81 <mask> 80 (Mode I), 0A 82 <command> 80 (Mode II), 0A 8x 00 00 (release),
// 0A 81 <key> 80 <code, 4 B> <round, 2 B> (long form).
struct KeyEvent {
  bool mode2{false};      // 82: Mode II command; 81: Mode I key mask
  uint8_t value{0};       // mask (channels 1, 2, 3 = 01, 02, 04) or command number
  bool released{false};
  bool has_id{false};     // long form
  uint32_t code{0};
  uint16_t round{0};
};
inline bool parse_key_event(const View &v, KeyEvent &e) {
  const uint8_t *m = v.msg();
  const size_t n = v.msg_len();
  if (v.proto() != link::DEP || (n != 4 && n != 10) || m[0] != SENDER_RECEIVER || (m[1] != 0x81 && m[1] != 0x82)) return false;
  if (m[3] != (m[2] ? 0x80 : 0x00)) return false;  // held: <key> 80; release: exactly 00 00
  e = KeyEvent{};
  e.mode2 = m[1] == 0x82;
  e.value = m[2];
  e.released = m[2] == 0;
  if (n == 10) {
    e.has_id = true;
    e.code = uint32_t(m[4]) << 24 | uint32_t(m[5]) << 16 | uint32_t(m[6]) << 8 | m[7];
    e.round = uint16_t(m[8] << 8 | m[9]);
  }
  return true;
}

// Learn report 0A 26 41 08 00 <key<<4> <serial BE 3> <counter BE 2> 00 00 (spec 6.4)
struct LearnReport {
  uint32_t serial{0};
  uint8_t key{0};
  uint16_t counter{0};
};
inline bool parse_learn(const View &v, LearnReport &r) {
  if (!is_dmp(v) || dev(v) != 0x0A || reg(v) != 0x26 || !(op(v) & F_EVT) || status(v) != 0 || data_len(v) < 8) return false;
  const uint8_t *d = data(v);
  r.key = d[0] >> 4;
  r.serial = uint32_t(d[1]) << 16 | uint32_t(d[2]) << 8 | d[3];
  r.counter = uint16_t(d[4] << 8 | d[5]);
  return true;
}

}  // namespace bust4::proto
