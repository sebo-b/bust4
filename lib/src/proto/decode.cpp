// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/proto/decode.h"
#include "bust4/proto/dep.h"
#include "bust4/proto/names.h"
#include "bust4/proto/records.h"
#include "bust4/proto/safety.h"

namespace bust4::proto {

using link::Addr;
using link::hex;

static std::string addr_str(Addr a) {
  if (a == link::BROADCAST) return "all";
  char t[8];
  snprintf(t, sizeof t, "%02X%02X", a.a, a.e);
  return t;
}

// spec 3, MSG[0]
static const char *sender(uint8_t id) {
  switch (id) {
    case SENDER_TOOL: return "Tool";
    case SENDER_WIFI: return "Wi-Fi interface";
    case SENDER_CU: return "CU";
    case SENDER_RECEIVER: return "Receiver";
  }
  return "?";
}

static std::string keys(uint8_t mask) {
  std::string s;
  for (int i = 0; i < 4; i++)
    if (mask & (1 << i)) {
      if (!s.empty()) s += "+";
      s += "ch" + std::to_string(i + 1);
    }
  return s.empty() ? "none" : s;
}

static std::string unknown_state(uint8_t s) {
  return "? " + hex(&s, 1) + (state_ambiguous(s) ? " (state 131/132 or command + 80, unknown)" : "");
}

static std::string decode_dep(const View &v) {
  const uint8_t *m = v.msg();
  size_t n = v.msg_len();
  if (n < 2) return "DEP " + hex(m, n);
  char t[64];
  uint8_t id = m[0], cls = m[1];
  StateEvent e;
  if (parse_state_event(v, e)) {
    const char *st = state_ambiguous(e.state) ? nullptr : state_name(e.state);
    std::string s = "CU state: " + (st ? std::string(st) : unknown_state(e.state));
    if (e.cause) {
      const char *c = cause_name(e.cause);
      s += ", by " + (c ? std::string(c) : "cause " + std::to_string(e.cause));
    }
    if (e.flash) {
      const char *f = flash_name(e.flash);
      s += ", flash " + std::to_string(e.flash) + (f ? std::string(" ") + f : "");
    }
    return s;
  }
  MovementEvent mv;
  if (parse_movement_event(v, mv)) {
    const char *st = state_ambiguous(mv.state) ? nullptr : state_name(mv.state);
    snprintf(t, sizeof t, " position %u", (unsigned) mv.position);
    return "CU moving: " + (st ? std::string(st) : unknown_state(mv.state)) + t;
  }
  if (cls == 0x82 && id != SENDER_RECEIVER && n >= 3) {
    const char *name = command_name(m[2]);
    return std::string(sender(id)) + " command: " + (name ? name : "?");
  }
  KeyEvent k;
  if (parse_key_event(v, k)) {
    if (k.released) return "Receiver key released";
    std::string s = k.mode2 ? "Receiver Mode II command " + std::to_string(k.value) : "Receiver Mode I key " + keys(k.value);
    if (k.has_id) {
      snprintf(t, sizeof t, ", remote %08lX round %u", (unsigned long) k.code, (unsigned) k.round);
      s += t;
    }
    return s;
  }
  if (cls == 0xC1 && n >= 3) return std::string(sender(id)) + " hold-to-run " + hex(m + 2, 1);
  return "DEP " + hex(m, n);
}

static std::string reg_text(uint8_t dev, uint8_t reg) {
  char t[8];
  snprintf(t, sizeof t, "%02X/%02X", dev, reg);
  const char *n = reg_name(dev, reg);
  return n ? std::string(t) + " " + n : std::string(t);
}

static std::string decode_dmp(const View &v, const DescLookup &lookup, bool hide) {
  uint8_t dv = dev(v), rg = reg(v), o = op(v);
  std::string name = reg_text(dv, rg);
  const uint8_t *d = data(v);
  size_t n = data_len(v);
  hide |= bool(reg_flags(dv, rg) & NEVER_SHOWN);  // a key's or certificate's value, whoever asks (spec 6.5)
  if (hide && n) {
    if (o & F_REQ) return (o & F_SET) ? "write " + name + " = (hidden)" : o == OP_GET ? "read " + name + " (hidden)" : "request " + name + " (hidden)";
    if (status(v) == 0) return name + ": (hidden)";
  }
  if (o & F_REQ) {
    if (o == OP_INFO) return "ask info " + name;
    if (o == OP_GET) {
      if (dv == 0x0A && rg == 0x25 && n >= 2) return "read slot " + std::to_string(d[0] << 8 | d[1]);
      if (n == 3) return "read " + name + "[" + std::to_string(d[0]) + "]";
      return "read " + name;
    }
    if (o & F_SET) return "write " + name + (n ? " = " + hex(d, n) : "");
    return "request " + name + " " + hex(d, n);
  }
  uint8_t st = status(v);
  LearnReport lr;
  if (parse_learn(v, lr)) {
    char t[64];
    snprintf(t, sizeof t, "Receiver learn report: remote %06lX key %u counter %u", (unsigned long) lr.serial, lr.key, lr.counter);
    return t;
  }
  if (st == 0xF0) return name + ": info not implemented";  // spec 4.3: the register exists
  if (st == 0xFD) return name + ": not supported";
  if (st == 0xFE) return name + ": no such device";
  if (st != 0 && st != 0xF1 && st != 0xF2) {
    char t[24];
    snprintf(t, sizeof t, ": status %02X", st);
    return name + t;
  }
  if (st == 0xF1 || st == 0xF2) return name + ": refused (status " + hex(&st, 1) + ")";
  if (!(o & (F_GET | F_SET)) && (o & F_ACK)) return name + " info: " + hex(d, n);  // run 09
  if (o & F_SET) return name + ": written";
  Remote r;
  if (dv == 0x0A && rg == 0x25 && (n == 10 || n == 12)) {
    if (slot_empty(d + 2, n - 2)) return "slot " + std::to_string(d[0] << 8 | d[1]) + ": empty";
    parse_record(d + 2, n - 2, r);
    char t[72];
    snprintf(t, sizeof t, "slot %d: remote %06lX key %u counter %u cmd %u", d[0] << 8 | d[1], (unsigned long) r.serial, r.key, r.counter, r.cmd);
    return t;
  }
  if (dv == 0x04 && rg == 0x01 && n >= 3) {
    const char *s = state_name(d[0]), *l = flash_name(d[2]);
    return name + ": " + (s ? s : "?") + ", last " + (l ? l : "?");
  }
  if (dv == 0x04 && rg == 0x00 && n >= 1) {
    const char *s = automation_type_name(d[0]);
    return name + ": " + (s ? s : "?");
  }
  if (dv == 0x00 && rg == 0x04 && n >= 1) return "WHO: " + std::string(d[0] == 4 ? "control unit" : d[0] == 0x0A ? "radio receiver" : hex(d, 1));
  if (dv == 0x04 && rg == 0xDA) {
    std::string s = name + ":";
    for (size_t i = 0; i < n; i++) {
      const char *l = flash_name(d[i]);
      s += i ? ", " : " ";
      s += l ? l : "?";
    }
    return s;
  }
  const Desc *desc = lookup ? lookup(v.from(), dv, rg) : nullptr;
  if (desc && desc->ok && n) {
    if (desc->flags & 0x80 && n >= 2) return name + "[" + std::to_string(d[0]) + "]: " + format_value(*desc, d + 1, n - 1);
    return name + ": " + format_value(*desc, d, n);
  }
  return name + ": " + (n ? ascii_or_hex(d, n) : "ok");
}

std::string decode_frame(const uint8_t *f, size_t len, const DescLookup &lookup, bool hide_value) {
  if (!link::frame_ok(f, len)) return "";
  View v{f, len};
  std::string head = addr_str(v.from()) + " > " + addr_str(v.to()) + ": ";
  if (v.proto() == link::DEP) return head + decode_dep(v);
  if (is_dmp(v)) return head + decode_dmp(v, lookup, hide_value);
  return head + "proto " + hex(f + 6, 1) + " " + hex(v.msg(), v.msg_len());
}

}  // namespace bust4::proto
