// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The control-unit pages (role tool): status and live events, run commands and hold-to-run, the menu walked one section
// at a time with each register's descriptor and value, register writes validated against the descriptor and read back,
// the diagnostic pages decoded as far as chapter 8 goes, and a text dump. Every frame through Core's control-unit
// client, so through the Gate. Never offered here: SETs of 04/0A, 0B, 0C, 11 and 13 (spec 5.2, 9.1; only raw send
// may), writes to registers the menu does not offer for editing (spec 4.6), reads of secrets and of registers whose read
// has side effects. 04/0F and 04/DE have their own actions (cu/goto, cu/selftest) and no register editor path.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include "bust4/proto/dep.h"
#include "bust4/proto/names.h"
#include "bust4/proto/product.h"
#include "bust4/proto/safety.h"
#include "cu_state.h"
#include "json.h"

namespace bust4::console {

namespace J = json;
using roles::Param;
using transport::Result;

namespace {
constexpr size_t MAX_ENTRIES = 160;  // menu entries kept: about 40 KB at most with their descriptors and values
constexpr size_t PARAMS_PAGE = 12;   // registers per response: about 6 KB of JSON
const uint8_t DIAG_REGS[] = {0xDA, 0xD0, 0xD1, 0xD2, 0xDE};  // 04/DE: the self-test's result (spec 5.2)

std::string hex2(uint32_t v) {
  char b[4];
  snprintf(b, sizeof b, "%02X", unsigned(v & 0xFF));
  return b;
}

// Two hex digits.
bool parse_hex8(const std::string &s, uint8_t &out) {
  if (s.size() != 2 || !isxdigit(uint8_t(s[0])) || !isxdigit(uint8_t(s[1]))) return false;
  out = uint8_t(strtoul(s.c_str(), nullptr, 16));
  return true;
}

class CuWrites : public transport::ReadOnly {
 public:
  const char *check(const uint8_t *f, size_t n) const override {
    const char *ro = ReadOnly::check(f, n);
    if (!ro || !link::frame_ok(f, n)) return ro;
    const link::View v{f, n};
    const uint8_t *m = v.msg();
    // <tool> 82 <command> 64, <tool> C1 <action> 64 (spec 3.1, 3.3)
    if (v.proto() == link::DEP && v.msg_len() == 4 && m[0] == proto::SENDER_TOOL && (m[1] == 0x82 || m[1] == 0xC1) &&
        m[3] == 0x64)
      return nullptr;
    if (proto::is_dmp(v) && proto::op(v) == proto::OP_SET) {
      // cu/goto's SET only, and only in the shape spec 5.2 gives: a malformed 04/0F frame is refused here too
      if (proto::dev(v) == 0x04 && proto::reg(v) == 0x0F)
        return proto::off(v) == 0 && proto::goto_data_ok(proto::data(v), proto::data_len(v))
                   ? nullptr
                   : "not the shape of a go-to-position SET (spec 5.2)";
      // cu/selftest's SET only: no data (spec 5.2)
      if (proto::dev(v) == 0x04 && proto::reg(v) == 0xDE)
        return proto::off(v) == 0 && proto::data_len(v) == 0 ? nullptr : "not the shape of a self-test SET (spec 5.2)";
      if (!never_written(proto::dev(v), proto::reg(v))) return nullptr;
    }
    return "not allowed by policy";
  }
};

const char *const KINDS[] = {"raw", "range", "list", "text", "trigger", "diag"};

std::string values_json(const Param &p) {
  std::string out;
  for (const auto &v : p.values) {
    std::string text;
    if (!v.empty()) text = p.desc.ok ? proto::format_value(p.desc, v.data(), v.size()) : proto::ascii_or_hex(v.data(), v.size());
    out += (out.empty() ? "" : ",");
    out += v.empty() ? "null"
                     : "{\"hex\":" + J::q(link::hex(v, "")) + ",\"text\":" + J::q(text) + ",\"num\":" +
                           (v.size() <= 4 ? J::num(proto::be_value(v.data(), v.size())) : "null") + "}";
  }
  return "[" + out + "]";
}

std::string desc_json(const proto::Desc &d) {
  if (!d.ok) return "null";
  std::string s = "{\"size\":" + J::num(d.size) + ",\"type\":" + J::num(d.type) + ",\"unit\":" + J::num(d.unit) +
                  ",\"unit_name\":" + J::q(proto::unit_label(d.unit)) + ",\"kind\":" + J::q(KINDS[int(d.kind)]) +
                  ",\"read_only\":" + J::b(d.read_only) + ",\"indexes\":" +
                  J::num((d.flags & 0x80) ? d.idx_count : 0);
  if (d.has_range)
    s += ",\"min\":" + J::num(d.min) + ",\"max\":" + J::num(d.max) + ",\"step\":" + J::num(d.step ? d.step : 1) +
         ",\"scale\":" + J::num(d.scale) + ",\"divide\":" + J::b(d.flags & 0x10) + ",\"multiply\":" + J::b(d.flags & 0x20);
  if (d.kind == proto::Kind::LIST) {
    std::string items;
    // v: the wire value; c: the code it stands for. They differ on a list by index (spec 4.5).
    for (size_t i = 0; i < d.items.size(); i++)
      items += (items.empty() ? "{\"v\":" : ",{\"v\":") + J::num(d.by_index() ? i : d.items[i]) + ",\"c\":" +
               J::num(d.items[i]) + ",\"l\":" + J::q(proto::list_text(d, i)) + "}";
    s += ",\"items\":[" + items + "]";
  }
  return s + "}";
}

// ---------------- diagnostic pages, as far as chapter 8 goes

struct Bit {
  uint8_t byte, mask;
  const char *name;
  const char *key;  // the UI's table key for the name (web/i18n)
};
// 04/D1, spec 8.4: the bits whose number the spec gives. Which bits a unit has is in the descriptor, in a layout the
// spec does not give: every bit is shown.
const Bit IO_BITS[] = {
    {0, 0x01, "Halt (set = OK)", "io.halt"}, {0, 0x02, "Input 1", "io.input1"}, {0, 0x04, "Input 2", "io.input2"},
    {0, 0x08, "Input 3", "io.input3"}, {0, 0x10, "Loop 1", "io.loop1"}, {0, 0x20, "Loop 2", "io.loop2"},
    {2, 0x01, "Open limit M1", "io.open_m1"}, {2, 0x02, "Close limit M1", "io.close_m1"},
    {2, 0x04, "Open limit M2", "io.open_m2"}, {2, 0x08, "Close limit M2", "io.close_m2"},
    {2, 0x10, "Release M1", "io.release_m1"}, {2, 0x20, "Release M2", "io.release_m2"},
    {2, 0x40, "Direction (set = left)", "io.direction"}, {2, 0x80, "Motor (set = M1)", "io.motor"},
    {3, 0x01, "Encoder state, bit 0 (set = fault)", "io.encoder0"},
    {3, 0x02, "Encoder state, bit 1 (set = fault)", "io.encoder1"},
    {9, 0x08, "Battery", "io.battery"}, {9, 0x10, "Mains frequency (set = 60 Hz)", "io.mains60"},
    {12, 0x01, "Output overload, bit 0 (which output: not stated)", "io.overload0"},
    {12, 0x02, "Output overload, bit 1 (which output: not stated)", "io.overload1"},
    {12, 0x04, "Output overload, bit 2 (which output: not stated)", "io.overload2"},
};
// 04/D1, spec 8.4: what the spec lists in a byte without saying which bit is which; the byte is shown raw beside it
const char *io_listed(size_t i) {
  switch (i) {
    case 1: return "Buttons 1-3";
    case 3: return "Encoder state and input M1/M2";
    case 4: return "Outputs: M1, M2, out 1, 2, 3, fan, green, red";
    case 6: return "Radio inputs 1-4";
    case 9: return "Thermal, heating, stand-by, battery (b3), mains frequency (b4), automatic opening";
    case 10: return "Errors: positions, BlueBus, halt, function, regulations, map 1, map 2";
    case 12: return "Encoder overtravel";
    case 13: return "UNKNOWN";
    case 14: case 15: return "Inputs and outputs 4-6";
  }
  return nullptr;
}
// 04/D1, spec 8.4: whole bytes
const char *io_byte(size_t i, uint8_t v) {
  if (i == 5) {
    static const char *const T[] = {nullptr, "B1", "B2 (meaning UNKNOWN)", "NC", "NO", nullptr, "8k2 edge"};
    return v < 7 && T[v] ? T[v] : "UNKNOWN";
  }
  if (i == 11) {
    static const char *const T[] = {"OK", "Threshold 1", "Threshold 2", "Motor alarm"};
    return v < 4 ? T[v] : "UNKNOWN";
  }
  return "";
}
const char *io_byte_name(size_t i) {
  return i == 5 ? "STOP input type" : i == 7 ? "Bus command inputs, Mode I" : i == 8 ? "Bus command inputs, Mode II"
                                        : i == 11 ? "Limiter" : nullptr;
}
const char *io_byte_key(size_t i) {
  return i == 5 ? "io.stop_type" : i == 7 ? "io.mode1" : i == 8 ? "io.mode2" : i == 11 ? "io.limiter" : nullptr;
}

// 04/D2, spec 8.5: 16-bit words. A scaled word's full scale is in the descriptor, in a layout the spec does not give:
// shown raw.
struct Word {
  const char *name, *key;
  bool scaled;
};
const Word HW_WORDS[] = {{"Work time (s)", "hw.work_time", false},
                         {"Pause time (s)", "hw.pause_time", false},
                         {"Courtesy light time (s)", "hw.courtesy_time", false},
                         {"Mean bus current", "hw.bus_current", true},
                         {"Service voltage (V)", "hw.service_voltage", false},
                         {"Torque M1", "hw.torque_m1", true},
                         {"Torque M2", "hw.torque_m2", true},
                         {"Temperature (°C)", "hw.temperature", false},
                         {"Voltage M1", "hw.voltage_m1", true},
                         {"Voltage M2", "hw.voltage_m2", true},
                         {"Speed M1", "hw.speed_m1", true},
                         {"Speed M2", "hw.speed_m2", true}};

// 04/D0, spec 8.3
const char *const PHOTOS[] = {"Photo", "Photo II", "Photo 1", "Photo 1 II", "Photo 2", "Photo 3", "Photo 2 II"};
const char *const EDGES[] = {"FTA", "FTD", "FTB", "FTC"};
const char *const SLAVE_STATES[] = {"Stopped", "Opening", "Closing", "Open", "Closed", "Halt", "Overcurrent", "Anomaly"};
// The UI's table keys for the same, static so every one is a literal the web test can find
const char *const PHOTO_KEYS[] = {"bb.photo.0", "bb.photo.1", "bb.photo.2", "bb.photo.3",
                                  "bb.photo.4", "bb.photo.5", "bb.photo.6"};
const char *const EDGE_KEYS[] = {"bb.edge.0", "bb.edge.1", "bb.edge.2", "bb.edge.3"};
const char *const CMD_KEYS[] = {"bb.cmd.0", "bb.cmd.1", "bb.cmd.2", "bb.cmd.3"};
const char *const SLAVE_STATE_KEYS[] = {"bb.slave_state.0", "bb.slave_state.1", "bb.slave_state.2", "bb.slave_state.3",
                                        "bb.slave_state.4", "bb.slave_state.5", "bb.slave_state.6", "bb.slave_state.7"};

// ho7124: the unit is recognised as HO7124 (spec 5.1), whose D2 converter words spec 8.5 gives
std::string decode_diag(uint8_t reg, const Param &p, bool ho7124) {
  const link::Bytes &d = p.values.empty() ? link::Bytes{} : p.values[0];
  std::string out;
  auto add = [&out](const std::string &item) { out += (out.empty() ? "" : ",") + item; };
  auto bit = [&d](size_t b, uint8_t m) { return b < d.size() && (d[b] & m); };
  if (reg == 0xDE) {  // spec 5.2: 1 byte, the last self-test's state; 2 on MC800, one per stage, not decoded
    static const char *const T[] = {"Not run", "Measuring", "Passed", "Failed"};
    if (d.size() == 2) return "\"stages\":[" + J::num(d[0]) + "," + J::num(d[1]) + "]";
    if (d.size() != 1) return "\"short\":true";
    return "\"result\":" + J::num(d[0]) + ",\"name\":" + J::q(d[0] < 4 ? T[d[0]] : "UNKNOWN");
  }
  if (reg == 0xDA) {  // spec 8.2: byte 0 the most recent, each a fault code (spec 7.3)
    for (size_t i = 0; i < d.size(); i++)
      add("{\"i\":" + J::num(i) + ",\"v\":" + J::num(d[i]) + ",\"name\":" + J::q(proto::flash_name(d[i])) + "}");
    return "\"entries\":[" + out + "]";
  }
  if (reg == 0xD1) {
    if (d.size() < 14) return "\"short\":true";  // 14 or more bytes (spec 8.4): a short page is not decoded
    uint8_t named[256] = {};
    for (const Bit &e : IO_BITS) {
      named[e.byte] |= e.mask;
      if (e.byte < d.size())
        add("{\"key\":" + J::q(e.key) + ",\"name\":" + J::q(e.name) + ",\"on\":" + J::b(bit(e.byte, e.mask)) + "}");
    }
    for (size_t i : {5, 7, 8, 11}) {
      named[i] = 0xFF;
      if (i < d.size())
        add("{\"key\":" + J::q(io_byte_key(i)) + ",\"name\":" + J::q(io_byte_name(i)) + ",\"v\":" + J::num(d[i]) +
            ",\"text\":" + J::q(io_byte(i, d[i])) + "}");
    }
    std::string rest;
    for (size_t i = 0; i < d.size() && i < 256; i++) {
      const uint8_t m = uint8_t(~named[i]);
      if (m)
        rest += (rest.empty() ? "{\"byte\":" : ",{\"byte\":") + J::num(i) + ",\"hex\":" + J::q(hex2(d[i])) + ",\"bits\":" +
                J::q(hex2(m)) + ",\"spec\":" + J::q(io_listed(i)) + "}";
    }
    return "\"fields\":[" + out + "],\"undecoded\":[" + rest + "]";
  }
  if (reg == 0xD2) {
    std::string rest;
    for (size_t w = 0; w * 2 + 1 < d.size(); w++) {
      const uint32_t v = d[w * 2] << 8 | d[w * 2 + 1];
      if (w >= sizeof HW_WORDS / sizeof *HW_WORDS) {
        rest += (rest.empty() ? "{\"word\":" : ",{\"word\":") + J::num(w) + ",\"v\":" + J::num(v) + "}";
        continue;
      }
      // spec 8.5: on HO7124 words 5, 6, 8 and 9 have the converter's range 0FFF as full scale, a share of it, no unit
      const bool converter = ho7124 && (w == 5 || w == 6 || w == 8 || w == 9);
      add("{\"word\":" + J::num(w) + ",\"key\":" + J::q(HW_WORDS[w].key) + ",\"name\":" + J::q(HW_WORDS[w].name) +
          ",\"v\":" + J::num(v) + ",\"scaled\":" + J::b(HW_WORDS[w].scaled) +
          (converter ? ",\"converter\":true,\"pct\":" + J::num(v * 100 / 0x0FFF) : std::string()) + "}");
    }
    return "\"fields\":[" + out + "],\"undecoded\":[" + rest + "]";
  }
  if (reg == 0xD0) {
    if (d.size() < 27) return "\"short\":true";  // 27 bytes (spec 8.3): a short page reads as nothing wrong, so not decoded
    // One status per device, the first rule of spec 8.3's reduction that applies: absent, standby, not_working, error,
    // then on/off (unreported: a photo whose bit in byte 11 is clear has no beam state), or the slave's own state.
    // on: -1 no beam or count to report, -2 the slave (its state from byte 17).
    const bool all_standby = bit(1, 0x10);
    auto dev = [&](const char *group, const char *key, const char *name, uint8_t inst_b, uint8_t m, uint8_t bad_b,
                   const std::string &more, bool standby, bool error, int on) {
      const char *st = !bit(inst_b, m) ? "absent" : standby ? "standby" : bit(bad_b, m) ? "not_working" : error ? "error"
                       : on == -2 ? "state" : on < 0 ? "unreported" : on ? "on" : "off";
      add("{\"group\":" + J::q(group) + ",\"key\":" + J::q(key) + ",\"name\":" + J::q(name) + ",\"installed\":" +
          J::b(bit(inst_b, m)) + ",\"not_working\":" + J::b(bit(bad_b, m)) + more + ",\"status\":" + J::q(st) + "}");
    };
    for (uint8_t i = 0; i < 7; i++) {
      const uint8_t m = uint8_t(1 << i);
      dev("photo", PHOTO_KEYS[i], PHOTOS[i], 2, m, 6,
          ",\"test\":" + std::string(J::b(bit(10, m))) + ",\"supported\":" + J::b(bit(11, m)) + ",\"clear\":" +
              J::b(bit(19, m)),
          all_standby || bit(12, 0x80), bit(10, m) && bit(0, 0x08), bit(11, m) ? int(bit(19, m)) : -1);
    }
    for (uint8_t i = 0; i < 4; i++)  // byte 20: two bits per slot in the edge bits' order, low bit set = free
      dev("edge", EDGE_KEYS[i], EDGES[i], 3, uint8_t(1 << i), 7,
          ",\"clear\":" + std::string(J::b(bit(20, uint8_t(1 << (2 * i))))), all_standby, false,
          bit(20, uint8_t(1 << (2 * i))));
    for (uint8_t i = 0; i < 4; i++) {
      char n[8];
      snprintf(n, sizeof n, "CMD %u", i + 1);
      dev("command", CMD_KEYS[i], n, 4, uint8_t(1 << i), 8,
          ",\"count\":" + J::q(hex2(d[21 + i] & 0x3F)), all_standby, false, (d[21 + i] & 0x3F) != 0);
    }
    // byte 21 bits 6, 7: "set = beam clear (assumed)" (spec 8.3)
    dev("photo_open", "bb.photo_open", "Photo open", 4, 0x20, 8,
        ",\"clear\":" + std::string(J::b(bit(21, 0x40))) + ",\"assumed\":true", all_standby, false, bit(21, 0x40));
    dev("photo_open", "bb.photo_open2", "Photo open II", 4, 0x40, 8,
        ",\"clear\":" + std::string(J::b(bit(21, 0x80))) + ",\"assumed\":true", all_standby, false, bit(21, 0x80));
    dev("slave", "bb.slave", "Slave motor", 5, 0x01, 9,
        ",\"state\":" + J::num(d[17] & 7) + ",\"state_key\":" + J::q(SLAVE_STATE_KEYS[d[17] & 7]) +
            ",\"state_name\":" + J::q(SLAVE_STATES[d[17] & 7]),
        all_standby, false, -2);
    return "\"bus\":{\"phototest_failed\":" + std::string(J::b(bit(0, 0x08))) + ",\"standby_all\":" +
           J::b(bit(1, 0x10)) + ",\"service_test_failed\":" + J::b(bit(1, 0x80)) + ",\"photos_standby\":" +
           J::b(bit(12, 0x80)) + "},\"devices\":[" + out + "]";
  }
  return "";
}

const char *page_reg_name(uint8_t reg) {
  return reg == 0xDA ? "log" : reg == 0xD0 ? "bluebus" : reg == 0xD1 ? "io" : reg == 0xD2 ? "hw" : reg == 0xDE ? "selftest"
                                                                                                 : nullptr;
}
}  // namespace

const transport::Policy &cu_writes() {
  static const CuWrites p;
  return p;
}

// 04/11 and 13 overwrite positions (spec 9.1; the floor refuses them anyway, raw send only), 04/0F has its own action
// (cu/goto, spec 5.2), never a register value. Device 00 has no descriptors (spec 4.5): nothing to validate a value
// against (00/F0, the bootloader, the floor refuses as well, spec 10). Nor do a receiver's registers (spec 4.5), and it
// has no menu (spec 4.6): its remote memory, learn mode, PIN and configuration word have their own client and checks
// (spec 6.3-6.6); nothing else of device 0A is written. The menu's actions 04/0A, 0B and 0C (spec 9.1: a search,
// position learning, an erase) are written like the menu's other actions: offered by the menu, in service mode, the
// value typed again, a trigger 1 only (no 0B abort). 04/DE has its own action too (cu/selftest, spec 5.2), and a power
// supply's model provisioning 11/11 a tool must not write (spec 5.3).
bool never_written(uint8_t dev, uint8_t reg) {
  return dev == 0x00 || dev == 0x0A || (dev == 0x04 && (reg == 0x0F || reg == 0x11 || reg == 0x13 || reg == 0xDE)) ||
         (dev == 0x11 && reg == 0x11);
}

// ---------------- state

namespace {
const char *const STALE = "the menu changed or the unit came back since it was read: read it again";
}

// What was read under the connection count gen still counts: neither the host's count nor the page's moved since.
bool Console::current_(const CuState &c, uint32_t gen) const { return c.gen == gen && hub_.cu_generation() == gen; }
bool Console::cu_current_(uint32_t gen) const { return current_(*cs_, gen); }

bool Console::stale_(const CuState &c) const {
  if (&c != cs_.get())
    return c.known && (!current_(c, c.gen) || type_of_(c.node) != int(c.type) || seen_(c.node) != c.seen);
  Addr a;
  return c.known && (!current_(c, c.gen) || !cu_addr_(a) || !c.node.same_node(a));
}
bool Console::cu_stale_() const { return stale_(*cs_); }

namespace {
constexpr size_t MAX_DEVS = 4;      // other nodes whose menus are kept
constexpr size_t AUTO_VALUES = 16;  // a menu this short has its values read with it when the page asks (auto=1)
}  // namespace

bool Console::op_refused_(const CuState &c, Response &out, uint32_t now) const {
  if (!hub_.may_transmit()) out = bus_fail_(BUS_CLOSED, now);
  else if (c.job && c.job->running)
    out = fail_(409, "job_running", "a section read or dump runs: wait for it or cancel it", now);
  else if (!core_.cu_idle())
    out = fail_(409, "in_progress", "another control-unit operation of the console is still running: try again", now);
  else if (hub_.cu_busy())
    out = fail_(409, "cu_busy", "the device's own control-unit operation runs: try again in a moment", now);
  else return false;
  return true;
}

Console::CuState *Console::menu_state_(const Request &r, Response &out, uint32_t now, bool op) {
  Addr a, cu;
  const bool own = cu_addr_(cu);
  if (r.has("addr") && !J::parse_addr(r.arg("addr"), a)) {
    out = fail_(400, "args", "addr: a node's address, four hex digits", now);
    return nullptr;
  }
  if (!r.has("addr") || (own && a.same_node(cu))) return cu_ready_(out, cu, now, op) ? cs_.get() : nullptr;
  // A node heard with its profile known (WHO, spec 4.5), or the host's receiver; one device, not a broadcast (spec 2.3)
  const int type = type_of_(a);
  if (type < 0 || a.a == 0xFF || (a.e & 0x7F) == 0x7F) {
    out = fail_(409, "unknown_node", "no node of a known type heard at that address: scan the bus first", now);
    return nullptr;
  }
  const uint32_t gen = hub_.cu_generation(), seen = seen_(a);
  auto it = std::find_if(devs_.begin(), devs_.end(), [&](const auto &d) { return d->node.same_node(a); });
  if (it == devs_.end()) {
    if (!op) {  // only shown: nothing read of it, and no other node's state goes for it
      if (!blank_) blank_ = std::make_unique<CuState>();
      *blank_ = CuState{};
      blank_->node = a;
      blank_->known = true;
      blank_->gen = gen;
      blank_->seen = seen;
      blank_->type = blank_->dev = uint8_t(type);
      return blank_.get();
    }
    if (devs_.size() >= MAX_DEVS) {
      // The oldest goes, unless something of ours may still answer into it
      if (!core_.cu_idle() || (devs_[0]->job && devs_[0]->job->running)) {
        out = fail_(409, "in_progress", "another control-unit operation of the console is still running: try again", now);
        return nullptr;
      }
      if (core_.has_cu()) cu_().forget(devs_[0]->node);
      devs_.erase(devs_.begin());
    }
    devs_.push_back(std::make_unique<CuState>());
    it = devs_.end() - 1;
  }
  CuState &c = **it;
  const bool job = c.job && c.job->running;
  // The host's connection, the node's WHO answer or identity changed, or a scan did not find it: nothing read counts
  if (c.known && (c.gen != gen || c.type != type || c.seen != seen) && !job) {
    if (core_.has_cu()) cu_().forget(c.node);
    const uint32_t menus = c.menus;
    c = CuState{};
    c.menus = menus + 1;
  }
  if (!c.known) {
    c.node = a;
    c.known = true;
    c.gen = gen;
    c.seen = seen;
    c.type = c.dev = uint8_t(type);
  }
  if (op && op_refused_(c, out, now)) return nullptr;
  return &c;
}

Console::CuState *Console::menu_view_(const Request &r, Response &out, uint32_t now) {
  if (r.has("addr")) return menu_state_(r, out, now, false);
  Addr a;
  if (!hub_.control_unit_role() && cu_addr_(a)) cu_ready_(out, a, now, false);
  return cs_.get();
}

bool Console::cu_ready_(Response &out, Addr &a, uint32_t now, bool op) {
  CuState &c = *cs_;
  if (hub_.control_unit_role()) {
    out = fail_(409, "role", "the bus speaks as the control unit here: no control-unit pages", now);
    return false;
  }
  if (!cu_addr_(a)) {
    out = fail_(409, "no_control_unit", "no control unit known: ask who is on the bus first", now);
    return false;
  }
  const uint32_t gen = hub_.cu_generation();
  const bool job = c.job && c.job->running;
  if (c.known && (!c.node.same_node(a) || c.gen != gen) && !job) {
    // Another unit, or the host lost it and it came back (it may be another unit): nothing read before counts
    if (core_.has_cu()) cu_().forget(c.node);
    const uint32_t menus = c.menus;
    c = CuState{};
    c.menus = menus + 1;
  }
  if (!c.known) {
    c.node = a;
    c.known = true;
    c.gen = gen;
  }
  return !op || !op_refused_(c, out, now);
}

void Console::cu_seen_(Addr from, const proto::StateEvent *e, const proto::MovementEvent *m, uint32_t now) {
  Addr a;
  if (!cu_addr_(a) || !from.same_node(a)) return;
  CuState &c = *cs_;
  if (e) {
    c.ev = *e;
    c.ev_seen = true;
    c.ev_at = now;
    c.ev_n++;
    if (e->flash || proto::state_diagnostic(e->state)) {
      c.fault = *e;
      c.fault_seen = true;
      c.fault_at = now;
    }
  } else {
    c.mv = *m;
    c.mv_seen = true;
    c.mv_at = now;
  }
}

static std::string state_json(uint8_t s) {
  // 83 and 84 have no name (spec 3.4)
  return J::num(s) + ",\"state_name\":" + J::q(proto::state_ambiguous(s) ? nullptr : proto::state_name(s)) +
         ",\"moving\":" + J::b(proto::state_moving(s));
}

std::string Console::cu_json_(uint32_t now) const {
  const CuState &c = *cs_;
  Addr a;
  const bool found = !hub_.control_unit_role() && cu_addr_(a);
  auto age = [now](uint32_t at) { return ",\"age_s\":" + J::num((now - at) / 1000); };
  std::string s = "\"found\":" + std::string(J::b(found)) + ",\"addr\":" + (found ? J::addr(a) : "null") +
                  ",\"busy\":{\"host\":" + J::b(hub_.cu_busy()) + ",\"console\":" + J::b(!core_.cu_idle()) + "}";
  const bool mine = found && c.known && c.node.same_node(a);
  // spec 5.1: the product from the identity strings, for what differs between them (8.1 here)
  const proto::Product kind = mine && c.id_read ? proto::classify_product(c.id.hw, c.id.fw) : proto::Product::OTHER;
  s += ",\"identity\":";
  if (mine && c.id_read) {
    const roles::Identity &i = c.id;
    s += "{\"maker\":" + J::q(i.maker) + ",\"product\":" + J::q(i.product) + ",\"hw\":" + J::q(i.hw) + ",\"fw\":" +
         J::q(i.fw) + ",\"description\":" + J::q(i.description) + ",\"product_code\":" + J::q(i.product_code) +
         ",\"mac\":" + J::q(i.mac) + ",\"product_kind\":" + J::q(proto::product_name(kind)) + ",\"product_label\":" +
         J::q(proto::product_label(kind)) + ",\"automation_type\":" +
         J::num(i.automation_type) + ",\"automation_name\":" + J::q(proto::automation_type_name(i.automation_type)) +
         age(c.id_at) + "}";
  } else {
    s += "null";
  }
  std::string cmds;
  for (uint8_t k : mine && c.id_read ? c.id.commands : link::Bytes{}) {
    const link::Bytes f = link::make_frame(a, link::ME, link::DEP, proto::run_command(proto::SENDER_TOOL, k));
    cmds += (cmds.empty() ? "{\"code\":" : ",{\"code\":") + J::num(k) + ",\"name\":" + J::q(proto::command_name(k)) +
            ",\"free\":" + J::b(!Service::needs(f.data(), f.size())) + "}";
  }
  s += ",\"commands\":[" + cmds + "],\"status\":";
  if (mine && c.st_read) {
    const roles::Status &t = c.st;
    const bool flags = t.raw.size() > 1;
    const bool ho = kind == proto::Product::HO7124 || kind == proto::Product::HO7124_OLDER_FIRMWARE;
    const proto::Ho7124Flags hf = proto::ho7124_status_flags(t.flags);
    s += "{\"raw\":" + J::q(link::hex(t.raw, "")) + ",\"state\":" + state_json(t.state) + ",\"flags\":" +
         (flags ? J::num(t.flags) : "null") + ",\"ho7124\":" +
         (flags && ho ? "{\"positions_valid\":" + std::string(J::b(hf.positions_valid)) + ",\"no_search\":" +
                            J::b(hf.no_search) + ",\"parameters_ok\":" + J::b(hf.parameters_ok) + "}"
                      : "null") +
         ",\"battery\":" + (flags ? J::b(t.battery) : "null") +
         ",\"builtin_radio\":" + (flags ? J::b(t.builtin_radio) : "null") + ",\"modular\":" +
         (flags ? J::b(t.modular) : "null") + ",\"last\":" + (t.raw.size() > 2 ? J::num(t.last) : "null") +
         ",\"last_name\":" + J::q(t.raw.size() > 2 ? proto::flash_name(t.last) : nullptr) + ",\"advanced\":" +
         (t.raw.size() > 3 ? J::num(t.advanced) : "null") + ",\"advanced_name\":" +
         J::q(t.raw.size() > 3 ? proto::advanced_name(t.advanced) : nullptr) + ",\"modules\":" +
         (t.has_modules ? "{\"installed\":" + J::num(t.installed) + ",\"error\":" + J::num(t.in_error) +
                              ",\"boot\":" + J::num(t.in_boot) + "}"
                        : "null") +
         age(c.st_at) + "}";
  } else {
    s += "null";
  }
  s += ",\"event\":";
  if (mine && c.ev_seen)
    s += "{\"n\":" + J::num(c.ev_n) + ",\"state\":" + state_json(c.ev.state) + ",\"cause\":" + J::num(c.ev.cause) + ",\"cause_name\":" +
         J::q(proto::cause_name(c.ev.cause)) + ",\"flash\":" + J::num(c.ev.flash) + ",\"flash_name\":" +
         J::q(proto::flash_name(c.ev.flash)) + age(c.ev_at) + "}";
  else s += "null";
  s += ",\"diagnostic\":";
  if (mine && c.fault_seen)
    s += "{\"state\":" + state_json(c.fault.state) + ",\"cause\":" + J::num(c.fault.cause) + ",\"cause_name\":" +
         J::q(proto::cause_name(c.fault.cause)) + ",\"flash\":" + J::num(c.fault.flash) + ",\"flash_name\":" +
         J::q(proto::flash_name(c.fault.flash)) + age(c.fault_at) + "}";
  else s += "null";
  s += ",\"movement\":";
  if (mine && c.mv_seen) s += "{\"state\":" + state_json(c.mv.state) + ",\"position\":" + J::num(c.mv.position) + age(c.mv_at) + "}";
  else s += "null";
  s += ",\"positions\":";
  if (mine && c.pos_read) {
    std::string v;
    for (const auto &p : c.pos.values) {
      int st;
      v += (v.empty() ? "" : ",");
      v += p.error ? "{\"error\":" + J::q(err_code(p.error, st, "failed")) + "}"
                   : "{\"raw\":" + J::num(p.raw) + ",\"text\":" + J::q(p.text) + "}";
    }
    s += "{\"values\":[" + v + "]" + age(c.pos_at) + "}";
  } else {
    s += "null";
  }
  s += ",\"goto\":";
  if (mine && c.goto_read)
    s += "{\"read\":true,\"supported\":" + std::string(J::b(c.goto_ok)) + ",\"single\":" + J::b(c.goto_single) +
         ",\"raw\":" + J::q(link::hex(c.goto_raw, "")) + "}";
  else s += "null";
  return s;
}

// GET cu: what was last read and heard of the control unit. No bus traffic.
void Console::cu_get_(const Request &, Reply reply, uint32_t now) {
  Response out;
  Addr a;
  if (!hub_.control_unit_role() && cu_addr_(a)) cu_ready_(out, a, now, false);
  reply({200, "application/json", reply_("ok", cu_json_(now), now)});
}

// POST cu/read[?identity=1]: identity and the command list (spec 4.5) when not read yet, then the status (spec 8.1) and
// the positions (04/11 by its descriptor). A read: free. What it read goes to the host too.
void Console::cu_read_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now)) return reply(out);
  CuState &c = *cs_;
  roles::CuClient &cu = cu_();
  const uint32_t gen = c.gen;  // what comes back after the host's connection count changed is dropped
  if (!c.id_read || r.arg("identity") == "1")
    cu.identity(a, [this, gen](const roles::Identity &id) {
      if (id.error || !cu_current_(gen)) return;
      cs_->id = id;
      cs_->id_read = true;
      cs_->id_at = core_.now();
    }, now);
  auto err = std::make_shared<const char *>(nullptr);
  cu.status(a, [this, a, err, gen](const roles::Status &s) {
    *err = s.error;
    if (s.error || !cu_current_(gen)) return;
    cs_->st = s;
    cs_->st_read = true;
    cs_->st_at = core_.now();
    status_seen_(a, s);
    hub_.cu_status(a, s);
  }, now);
  auto rep = std::make_shared<Reply>(std::move(reply));
  // 04/0F, a safe GET (spec 5.2), so the page offers go-to-position only where the unit has it. Shown raw: the GET is
  // reversed on RB500HS and nothing tells which unit it is.
  cu.goto_supported(a, [this, gen](const roles::Goto &g) {
    if (g.error || !cu_current_(gen)) return;
    cs_->goto_read = true;
    cs_->goto_ok = g.supported;
    cs_->goto_single = g.single_leaf;
    cs_->goto_raw = g.value;
  }, now);
  cu.positions(
      a,
      [this, rep, err, gen](const roles::Positions &ps) {
        const uint32_t t = core_.now();
        if ((!ps.error || !ps.values.empty()) && cu_current_(gen)) {
          cs_->pos = ps;
          cs_->pos_read = true;
          cs_->pos_at = t;
        }
        if (*err) {
          int status;
          const char *code = err_code(*err, status, *err == roles::REFUSED ? "device_refused" : "failed", 502);
          return (*rep)(fail_(status, code, *err, t, cu_json_(t)));
        }
        (*rep)({200, "application/json", reply_("ok", cu_json_(t), t)});
      },
      now, [this, a, gen](const proto::Desc &d, size_t i, const roles::Position &p) {
        if (cu_current_(gen)) hub_.cu_position(a, d, i, p);
      });
}

// POST cu/command?cmd=HH[&confirm=HH]: a run command from the unit's own 04/08 list (spec 3.1, 3.2). The ordinary ones
// are free (what a remote could do); 1B, 1C and anything else the list has need service mode and confirm=<the code>.
// 02 is the Stop: the Stop path. No acknowledgement (spec 3.1): the status is read afterwards (spec 9.2).
bool Console::is_stop(const Request &r) {
  uint8_t cmd = 0;
  return r.post && (r.path == "stop" || (r.path == "cu/command" && parse_hex8(r.arg("cmd"), cmd) && cmd == 0x02));
}

void Console::cu_command_(const Request &r, Reply reply, uint32_t now) {
  uint8_t cmd = 0, conf = 0;
  if (!parse_hex8(r.arg("cmd"), cmd)) return reply(fail_(400, "args", "cmd: the command code, two hex digits", now));
  if (cmd == 0x02) return reply(stop());
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now, false)) return reply(out);
  // Left unreset only while a job runs: its command list may be another unit's
  if (cu_stale_()) return reply(fail_(409, "stale", STALE, now));
  const link::Bytes f = link::make_frame(a, link::ME, link::DEP, proto::run_command(proto::SENDER_TOOL, cmd));
  if (Service::needs(f.data(), f.size())) {
    if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
    if (!parse_hex8(r.arg("confirm"), conf) || conf != cmd)
      return reply(fail_(400, "confirm", "this command needs service mode and confirm=<its code>", now));
  }
  auto rep = std::make_shared<Reply>(std::move(reply));
  cu_().command(a, cmd, [this, rep, a, gen = cs_->gen](const Result &x) {
    if (x.event != Result::DONE && x.event != Result::FAILED) return;
    const uint32_t t = core_.now();
    if (x.event == Result::FAILED) {
      if (x.error == roles::NO_LIST)
        return (*rep)(fail_(409, "no_list", "the unit's command list is not read yet: read the status first", t));
      if (x.error == roles::NOT_LISTED)
        return (*rep)(fail_(409, "not_offered", "the unit does not list this command (04/08)", t));
      return (*rep)(bus_fail_(x.error, t));
    }
    (*rep)({200, "application/json", reply_("sent", "", t)});
    // Queued behind whatever the client runs, never skipped (spec 9.2)
    cu_().status(a, [this, a, gen](const roles::Status &s) {
      if (s.error || !cu_current_(gen)) return;
      cs_->st = s;
      cs_->st_read = true;
      cs_->st_at = core_.now();
      status_seen_(a, s);
      hub_.cu_status(a, s);
    }, t);
  }, now);
}

// POST cu/hold?action=HH&confirm=HH: hold-to-run (spec 3.3), service mode and confirm=<the action>. Not every unit
// supports it, and nothing tells which.
void Console::cu_hold_(const Request &r, Reply reply, uint32_t now) {
  uint8_t act = 0, conf = 0;
  if (!parse_hex8(r.arg("action"), act) || (act & 0x0F) > 2 || (act >> 4) > 1)
    return reply(fail_(400, "args", "action: 00, 01, 02 (motor 1) or 10, 11, 12 (motor 2)", now));
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now, false)) return reply(out);
  if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
  if (!parse_hex8(r.arg("confirm"), conf) || conf != act)
    return reply(fail_(400, "confirm", "hold-to-run needs confirm=<the action>", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.hold(a, act, [this, rep](const Result &x) {
    if (x.event == Result::DONE) (*rep)({200, "application/json", reply_("sent", "", core_.now())});
    else if (x.event == Result::FAILED) (*rep)(bus_fail_(x.error, core_.now()));
  }, now);
}

// POST cu/goto?leaf1=&leaf2=&confirm=: one SET of 04/0F (spec 5.2), offered only where the unit's GET answered. Service
// mode and a confirmation that repeats the target (leaf1, or leaf1,leaf2 on two leaves). Untested on hardware: no unit
// with this register was available.
void Console::cu_goto_(const Request &r, Reply reply, uint32_t now) {
  uint32_t leaf1 = 0, leaf2 = 0;
  if (!J::parse_uint(r.arg("leaf1"), 1000, leaf1) || !J::parse_uint(r.arg("leaf2"), 0xFFFF, leaf2) ||
      (leaf2 != 0xFFFF && leaf2 > 1000))
    return reply(fail_(400, "args", "leaf1: 0-1000; leaf2: 0-1000 or FFFF", now));
  if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now)) return reply(out);
  const CuState &c = *cs_;
  if (cu_stale_()) return reply(fail_(409, "stale", STALE, now));
  if (!c.goto_read || !c.goto_ok)
    return reply(fail_(409, "goto_unsupported", "the unit does not support go to position (04/0F): nothing was sent", now));
  if (c.goto_single && leaf2 != 0xFFFF)
    return reply(fail_(400, "args", "single-leaf unit: leaf2 must be FFFF", now));
  // the confirmation repeats the target: both leaves for a two-leaf unit, leaf 1 for a single-leaf one
  const std::string want = c.goto_single ? std::to_string(leaf1) : std::to_string(leaf1) + "," + std::to_string(leaf2);
  if (r.arg("confirm") != want)
    return reply(fail_(400, "confirm", "the confirmation must repeat the target (" + want + ")", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  cu_().go_to(a, leaf1, leaf2, [this, rep, a, gen = cs_->gen](const roles::GotoResult &g) {
    const uint32_t t = core_.now();
    // spec 4.3, 9.2: a refused or unacknowledged SET may have acted: the positions read back, as the hub does
    if (g.error == roles::REFUSED || g.error == transport::NO_ACK)
      cu_().positions(
          a,
          [this, gen](const roles::Positions &ps) {
            if ((!ps.error || !ps.values.empty()) && cu_current_(gen)) {
              cs_->pos = ps;
              cs_->pos_read = true;
              cs_->pos_at = core_.now();
            }
          },
          t, [this, a, gen](const proto::Desc &d, size_t i, const roles::Position &p) {
            if (cu_current_(gen)) hub_.cu_position(a, d, i, p);
          });
    if (g.error) {
      int st = 502;
      const char *code = g.error == roles::GOTO_UNSUPPORTED ? "goto_unsupported"
                         : g.error == roles::GOTO_TARGET    ? "args"
                         : g.error == roles::STOPPED        ? "stopped"
                         : g.error == roles::REFUSED         ? "device_refused"
                                                             : err_code(g.error, st, "failed", 502);
      if (g.error == roles::GOTO_UNSUPPORTED || g.error == roles::STOPPED) st = 409;
      if (g.error == roles::GOTO_TARGET) st = 400;
      return (*rep)(fail_(st, code, g.error, t));
    }
    const std::string fields = "\"sent\":true,\"acked\":" + std::string(J::b(g.acked)) + ",\"status\":" +
                               J::num(g.status) + ",\"moved\":" + J::b(g.moved);
    (*rep)({200, "application/json", reply_("sent", fields, t)});
  }, now);
}

// ---------------- the menu and its registers

std::string Console::menu_json_(const CuState &c, uint32_t now) const {
  std::string secs;
  for (size_t i = 0; i < c.sections.size(); i++) {
    const auto &s = c.sections[i];
    size_t read = 0, skip = 0;  // skip: walked, but no value is read (side effects or a secret)
    for (size_t e = s.first; e < s.first + s.count; e++) {
      read += c.entries[e].read;
      skip += c.entries[e].read && c.entries[e].p.no_read;
    }
    std::string parts;
    for (const auto &x : s.parts)
      parts += (parts.empty() ? "{\"reg\":" : ",{\"reg\":") + J::q(hex2(x.first)) + ",\"name\":" + J::q(x.second) + "}";
    secs += (secs.empty() ? "{\"n\":" : ",{\"n\":") + J::num(i) + ",\"head\":" + (s.head ? J::q(hex2(s.head)) : "null") +
            ",\"title\":" + J::q(s.title) + ",\"parts\":[" + parts + "],\"count\":" + J::num(s.count) + ",\"read\":" +
            J::num(read) + ",\"skip\":" + J::num(skip) + "}";
  }
  const bool cu = c.type == 0x04;
  std::string job = "null";
  if (const auto &j = c.job)
    job = "{\"kind\":" + J::q(j->dump ? "dump" : j->all ? "values" : "section") + ",\"running\":" + J::b(j->running) +
          ",\"code\":" + J::q(j->code) + ",\"error\":" + (j->error.empty() ? "null" : J::q(j->error)) + ",\"section\":" +
          std::to_string(j->section) + ",\"done\":" + J::num(j->done) + ",\"total\":" +
          J::num(j->dump ? c.entries.size() + (cu ? 1 + sizeof DIAG_REGS : 0) : j->end - j->next + j->done) +
          ",\"failed\":" + J::num(j->failed) + "}";
  return "\"addr\":" + (c.known ? J::addr(c.node) : "null") + ",\"type\":" + J::q(hex2(c.type)) +
         ",\"menu\":{\"read\":" + std::string(J::b(c.menu_read)) + ",\"n\":" + J::num(c.menus) + ",\"age_s\":" +
         (c.menu_read ? J::num((now - c.menu_at) / 1000) : "null") + ",\"dev\":" + J::q(hex2(c.dev)) + ",\"entries\":" +
         J::num(c.entries.size()) + ",\"stale\":" + J::b(c.menu_read && c.gen != hub_.cu_generation()) +
         ",\"sections\":[" + secs + "]},\"job\":" + job;
}

// GET cu/menu[?addr=]: the sections of the menu last read, what of them was read, and the job. No bus traffic.
void Console::menu_get_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  const CuState *c = menu_view_(r, out, now);
  if (!c) return reply(out);
  reply({200, "application/json", reply_("ok", menu_json_(*c, now), now)});
}

// The menu's entries <flags> <register> (spec 4.6) as sections: a group heading (flag 08) starts one, named by its
// register (spec 5.2) under the headings above it (indent, bits 0-2). dev: the device of the registers.
static void menu_sections(Console::CuState &c, const link::Bytes &m, uint8_t dev) {
  c.entries.clear();
  c.sections.clear();
  c.dev = dev;
  std::vector<std::string> stack;
  std::vector<uint8_t> stack_regs;
  for (size_t i = 0; i + 1 < m.size() && c.entries.size() < MAX_ENTRIES; i += 2) {
    const uint8_t fl = m[i], reg = m[i + 1];
    if (!fl) continue;
    const int indent = fl & 7;
    if (fl & 0x08) {
      const char *name = proto::reg_name(dev, reg);
      stack.resize(std::max(indent, 1));
      stack_regs.resize(std::max(indent, 1));
      stack[std::max(indent - 1, 0)] = name ? name : hex2(dev) + "/" + hex2(reg);
      stack_regs[std::max(indent - 1, 0)] = reg;
      std::string title;
      Console::CuState::Section sec{reg, "", {}, c.entries.size(), 0};
      for (size_t d = 0; d < stack.size(); d++) {
        if (stack[d].empty()) continue;
        if (!title.empty()) title += " / ";
        title += stack[d];
        sec.parts.emplace_back(stack_regs[d], stack[d]);
      }
      sec.title = title;
      c.sections.push_back(std::move(sec));
      continue;
    }
    if (c.sections.empty()) c.sections.push_back({0, "", {}, 0, 0});
    c.sections.back().count++;
    Param p;
    c.entries.push_back({fl, reg, c.sections.size() - 1, false, p});
  }
}

// A control unit's and a power supply's menu is 00/10 with their profile; a receiver has none, its information menu
// 00/0F lists its information registers (spec 4.6, 6.1). Other devices are not asked for a menu.
static bool has_menu(uint8_t type) { return type == 0x04 || type == 0x11 || type == 0x0A; }

void Console::read_menu_(CuState *c, std::function<void(const char *, const Bytes &, uint8_t)> done, roles::OpId *op,
                         uint32_t now) {
  const Addr a = c->node;
  const uint8_t type = c->type;
  const roles::OpId id =
      type == 0x0A ? cu_().info_menu(a, [done](const char *e, const link::Bytes &x) { done(e, x, 0x00); }, now)
                   : cu_().menu(a, [done, type](const char *e, const link::Bytes &m) { done(e, m, type); }, now, type);
  if (op) *op = id;
}

// POST cu/menu[?addr=][&auto=1]: the menu (spec 4.6), one paged read. A new menu forgets the registers read under the
// old one. auto=1: a menu of at most AUTO_VALUES entries has every value read after it, one job (a read: free).
void Console::menu_read_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  CuState *c = menu_state_(r, out, now, true);
  if (!c) return reply(out);
  if (!has_menu(c->type)) return reply(fail_(409, "no_device_menu", "this kind of device has no menu (spec 4.6)", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  const bool values = r.arg("auto") == "1";
  read_menu_(c, [this, rep, c, values, gen = c->gen](const char *error, const link::Bytes &m, uint8_t dev) {
    const uint32_t t = core_.now();
    if (error) return (*rep)(error == roles::REFUSED ? fail_(502, "device_refused", error, t) : bus_fail_(error, t));
    if (!current_(*c, gen)) return (*rep)(fail_(409, "stale", STALE, t));
    menu_sections(*c, m, dev);
    c->menu_read = true;
    c->menu_at = t;
    c->menus++;
    if (values && !c->entries.empty() && c->entries.size() <= AUTO_VALUES) cu_job_(*c, -1, false, true, t);
    (*rep)({200, "application/json", reply_("ok", menu_json_(*c, t), t)});
  }, nullptr, now);
}

// One register of the menu as the page shows it. Offered for editing only where the menu lets the installer set it
// (20) and the descriptor is one that is written (spec 4.5, 4.6); never a register of never_written().
static void adopt_entry(Console::CuState::Entry &e, const Param &got, const std::string &path) {
  Param p = got;
  const proto::Desc &d = p.desc;
  p.in_menu = true;
  p.path = path;
  p.menu_action = roles::menu_action(p.dev, e.reg);
  p.writable = (e.flags & 0x20) && d.ok && !d.read_only &&
               (d.kind == proto::Kind::RANGE || d.kind == proto::Kind::LIST || d.kind == proto::Kind::TRIGGER) &&
               !never_written(p.dev, e.reg);
  // DANGER registers come confirmed from the client (roles make())
  p.confirm = p.confirm || p.menu_action || (d.ok && (d.type == 0x80 || d.type == 0x82));
  e.p = std::move(p);
  e.read = true;
}

// A read job: one section's registers (INFO, then the value unless the read has side effects or is a secret), every
// entry (all), or the dump: identity, menu, every section, and on a control unit status and the diagnostic pages. One
// step at a time, cancelable.
void Console::cu_job_(CuState &c, int section, bool dump, bool all, uint32_t now) {
  auto j = std::make_shared<CuState::Job>();
  j->dump = dump;
  j->all = all;
  j->section = section;
  j->gen = c.gen;
  if (dump) {
    j->step = c.id_read ? CuState::Job::MENU : CuState::Job::IDENTITY;
  } else if (all) {
    j->end = c.entries.size();
  } else {
    j->next = c.sections[size_t(section)].first;
    j->end = j->next + c.sections[size_t(section)].count;
  }
  (void) now;
  c.job = j;
  if (dump) c.dump = j;
  cu_job_next_(&c);
}

void Console::cu_job_next_(CuState *cp) {
  CuState &c = *cp;
  const auto j = c.job;
  if (!j || !j->running) return;
  const uint32_t now = core_.now();
  const Addr a = c.node;
  const bool own = cp == cs_.get();  // the host's control unit: what is read is handed to the host too
  auto over = [j](const char *code, const char *err = nullptr) {
    j->running = false;
    j->code = code;
    if (err) j->error = err;
  };
  // The host lost its unit or found another since the job started: nothing more is read or kept
  auto moved = [this, cp, j, over] { return stale_(*cp) || cp->gen != j->gen ? over("stale", STALE), true : false; };
  // An answer that did not come ends it: the unit is not answering, the rest would not either
  auto lost = [j, over, moved](const char *err) {
    if (j->cancelled || err == transport::CANCELLED) return over("cancelled"), true;
    if (moved()) return true;
    if (err != transport::NO_REPLY) return false;
    int st;
    over(err_code(err, st), err);
    return true;
  };
  if (j->cancelled) return over("cancelled");
  if (moved()) return;
  roles::CuClient &cu = cu_();
  using S = CuState::Job;
  switch (j->step) {
    case S::IDENTITY: {
      auto got = [this, cp, j, lost](const roles::Identity &id) {
        if (lost(id.error)) return;
        if (!id.error) {
          cp->id = id;
          cp->id_read = true;
          cp->id_at = core_.now();
        } else {
          j->failed++;
          j->failures.push_back("identity");
        }
        j->step = S::MENU;
        cu_job_next_(cp);
      };
      // Another node: its product, hardware and firmware (spec 5.1, 6.1); the control unit's own steps are 04's
      j->op = c.type == 0x04 ? cu.identity(a, got, now) : cu.about(a, got, now);
      return;
    }
    case S::MENU:
      if (!has_menu(c.type)) {  // its identity only
        j->step = S::OVER;
        return cu_job_next_(cp);
      }
      read_menu_(cp, [this, cp, j, lost](const char *error, const link::Bytes &m, uint8_t dev) {
        if (lost(error)) return;
        CuState &cs = *cp;
        if (!error) {
          menu_sections(cs, m, dev);
          cs.menu_read = true;
          cs.menu_at = core_.now();
          cs.menus++;  // under the job's connection count: stale if the host's changed meanwhile
        } else {
          j->failed++;
          j->failures.push_back("menu");
        }
        j->next = 0;
        j->end = cs.entries.size();
        j->step = S::ENTRIES;
        cu_job_next_(cp);
      }, &j->op, now);
      return;
    case S::ENTRIES: {
      if (j->next >= j->end) {
        j->step = j->dump && c.type == 0x04 ? S::STATUS : S::OVER;
        return cu_job_next_(cp);
      }
      const size_t i = j->next++;
      const uint8_t reg = c.entries[i].reg;
      const uint32_t menus = c.menus;
      if (proto::reg_flags(c.dev, reg) & proto::NO_SWEEP) {  // needs more than the register to be read (safety tables)
        Param p;
        p.node = a;
        p.dev = c.dev;
        p.reg = reg;
        p.status = 0;
        p.no_read = true;
        adopt_entry(c.entries[i], p, c.sections[c.entries[i].section].title);
        j->done++;
        return cu_job_next_(cp);
      }
      j->op = cu.read_param(
          a, c.dev, reg,
          [this, cp, j, i, a, menus, lost, own](const Param &p) {
            CuState &cs = *cp;
            // A failed or refused read again: what it showed is no longer known, nor whether it may be written
            const bool bad = (p.error && p.error != transport::CANCELLED) || (!p.error && p.status);
            if (bad && cs.menus == menus && i < cs.entries.size()) {
              cs.entries[i].read = false;
              cs.entries[i].p.writable = false;
            }
            if (lost(p.error)) return;
            j->done++;
            if (p.error || p.status) j->failed++;
            if (!p.error && !p.status && cs.menus == menus && i < cs.entries.size()) {
              adopt_entry(cs.entries[i], p, cs.sections[cs.entries[i].section].title);
              const Param &q = cs.entries[i].p;
              const bool indexed = q.desc.ok && (q.desc.flags & 0x80) && q.desc.idx_count;
              for (size_t k = 0; own && k < q.values.size() && current_(cs, j->gen); k++)
                if (!q.values[k].empty()) hub_.cu_value(a, q.dev, q.reg, indexed ? int(k) : -1, q.values[k]);
            }
            cu_job_next_(cp);
          },
          now);
      return;
    }
    case S::STATUS:
      j->op = cu.status(a, [this, cp, j, a, lost, own](const roles::Status &s) {
        if (lost(s.error)) return;
        j->done++;
        if (s.error) {
          j->failed++;
          j->failures.push_back("status 04/01");
        } else {
          cp->st = s;
          cp->st_read = true;
          cp->st_at = core_.now();
          status_seen_(a, s);
          if (own && current_(*cp, j->gen)) hub_.cu_status(a, s);
        }
        j->step = S::DIAG;
        cu_job_next_(cp);
      }, now);
      return;
    case S::DIAG: {
      if (j->diag >= sizeof DIAG_REGS) {
        j->step = S::OVER;
        return cu_job_next_(cp);
      }
      const uint8_t reg = DIAG_REGS[j->diag++];
      j->op = cu.read_param(a, 4, reg, [this, cp, j, reg, lost](const Param &p) {
        if (lost(p.error)) return;
        j->done++;
        // 04/DE is absent on some units (FD, spec 4.3, 5.2): not a failed read
        if (p.error || (p.status && !(reg == 0xDE && p.status == 0xFD))) {
          j->failed++;
          j->failures.push_back("04/" + hex2(reg));
        }
        if (!p.error) {
          cp->diag[reg] = p;
          cp->diag_at[reg] = core_.now();
        }
        cu_job_next_(cp);
      }, now);
      return;
    }
    case S::OVER:
      return over(j->failed ? "incomplete" : "complete");
  }
}

// POST cu/section?n=[&addr=]: read one section of the menu last read. A read: free.
void Console::section_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  CuState *c = menu_state_(r, out, now, true);
  if (!c) return reply(out);
  uint32_t n = 0;
  if (!c->menu_read) return reply(fail_(409, "no_menu", "read the menu first", now));
  if (!J::parse_uint(r.arg("n"), uint32_t(c->sections.size()) - 1, n) || c->sections.empty())
    return reply(fail_(400, "args", "n: a section number of the menu", now));
  cu_job_(*c, int(n), false, false, now);
  reply({200, "application/json", reply_("started", menu_json_(*c, now), now)});
}

// POST cu/dump[?addr=]: everything the dump shows read again (identity once, the menu, every register, and on a control
// unit status and diagnostics).
void Console::dump_read_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  CuState *c = menu_state_(r, out, now, true);
  if (!c) return reply(out);
  cu_job_(*c, -1, true, false, now);
  reply({200, "application/json", reply_("started", menu_json_(*c, now), now)});
}

// POST cu/cancel[?addr=]: the running job ends; a read on the bus is withdrawn. Free: it only stops.
void Console::cu_cancel_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  CuState *c = r.has("addr") ? menu_state_(r, out, now, false) : cs_.get();
  if (!c) return reply(out);
  const auto j = c->job;
  const bool running = j && j->running;
  if (running) {
    j->cancelled = true;
    cu_().cancel(j->op);
  }
  reply({200, "application/json", reply_(running ? "cancelled" : "idle", menu_json_(*c, now), now)});
}

// GET cu/params?section=&from=[&addr=]: the section's registers from entry number from on (the menu's order),
// PARAMS_PAGE per response, next: where the next page starts, null at the end. menu: the menu's number, so a page sees
// a new menu.
void Console::params_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  const CuState *cp = r.has("addr") ? menu_state_(r, out, now, false) : cs_.get();
  if (!cp) return reply(out);
  const CuState &c = *cp;
  uint32_t n = 0, from = 0;
  if (c.sections.empty() || !J::parse_uint(r.arg("section"), uint32_t(c.sections.size()) - 1, n) ||
      (r.has("from") && !J::parse_uint(r.arg("from"), UINT32_MAX, from)))
    return reply(fail_(400, "args", "section: a section number of the menu last read; from: an entry number", now));
  const auto &s = c.sections[n];
  size_t e = std::max<size_t>(from, s.first);
  const size_t end = s.first + s.count;
  const bool stale = c.gen != hub_.cu_generation();
  std::string rows;
  for (size_t k = 0; e < end && k < PARAMS_PAGE; e++, k++) {
    const auto &x = c.entries[e];
    const Param &p = x.p;
    int st;
    rows += (rows.empty() ? "{\"e\":" : ",{\"e\":") + J::num(e) + ",\"reg\":" + J::q(hex2(x.reg)) + ",\"name\":" +
            J::q(proto::reg_name(c.dev, x.reg)) + ",\"flags\":" + J::num(x.flags) + ",\"read\":" + J::b(x.read);
    if (x.read)
      rows += ",\"writable\":" + std::string(J::b(p.writable && !stale)) + ",\"confirm\":" + J::b(p.confirm) +
              ",\"action\":" + J::b(p.menu_action) + ",\"no_read\":" + J::b(p.no_read) + ",\"status\":" +
              J::num(p.status) + ",\"error\":" + (p.error ? J::q(err_code(p.error, st, "failed")) : "null") +
              ",\"desc\":" + desc_json(p.desc) + ",\"values\":" + values_json(p);
    rows += "}";
  }
  reply({200, "application/json",
         reply_("ok",
                "\"menu\":" + J::num(c.menus) + ",\"dev\":" + J::q(hex2(c.dev)) + ",\"stale\":" + J::b(stale) +
                    ",\"section\":" + J::num(n) + ",\"next\":" + (e < end ? J::num(e) : "null") + ",\"params\":[" +
                    rows + "]",
                now)});
}

// POST cu/param?e=&dev=&reg=&value=[&index=][&confirm=][&addr=]: one SET of a register read in this menu, validated
// against its descriptor first (range, step, list, index; spec 4.4, 9.1), never repeated, then read back, after a
// refusal too (spec 4.3). Service mode. A dangerous register, a trigger, a clear or a menu action needs
// confirm=<the value>. dev: the menu's device as cu/params gave it, so a request meant for another node never lands here.
void Console::param_set_(const Request &r, Reply reply, uint32_t now) {
  uint32_t e = 0, value = 0, index = 0, conf = 0;
  uint8_t reg = 0, dev_arg = 0;
  if (!J::parse_uint(r.arg("e"), UINT32_MAX, e) || !parse_hex8(r.arg("dev"), dev_arg) || !parse_hex8(r.arg("reg"), reg) ||
      !J::parse_uint(r.arg("value"), UINT32_MAX, value) || (r.has("index") && !J::parse_uint(r.arg("index"), 255, index)))
    return reply(fail_(400, "args",
                       "e: the entry number; dev, reg: two hex digits each; value: the wire value; index: 0-255", now));
  if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
  Response out;
  CuState *cp = menu_state_(r, out, now, true);
  if (!cp) return reply(out);
  CuState &c = *cp;
  if (e >= c.entries.size() || c.entries[e].reg != reg || c.dev != dev_arg || c.gen != hub_.cu_generation())
    return reply(fail_(409, "stale", STALE, now));
  if (!c.entries[e].read) return reply(fail_(409, "not_read", "read the register's section first", now));
  if (!c.entries[e].p.writable)
    return reply(fail_(403, "not_writable", "the menu does not offer it for editing, or its format is not written", now));
  if (r.has("confirm") && (!J::parse_uint(r.arg("confirm"), UINT32_MAX, conf) || conf != value))
    return reply(fail_(400, "confirm", "the confirmation must repeat the value", now));
  const int idx = r.has("index") ? int(index) : -1;
  auto rep = std::make_shared<Reply>(std::move(reply));
  const uint32_t menus = c.menus, gen = c.gen;
  const Addr a = c.node;
  const uint8_t dev = c.entries[e].p.dev;
  const bool own = cp == cs_.get();
  cu_().write_param(a, c.entries[e].p, idx, value, r.has("confirm"), [this, rep, cp, e, dev, reg, idx, a, menus, gen, value, own](const roles::WriteResult &w) {
    const uint32_t t = core_.now();
    CuState &cs = *cp;
    if (!w.sent) {
      int st = 400;
      const char *code = w.error == roles::NEEDS_CONFIRM ? "confirm"
                         : w.error == roles::NOT_WRITABLE ? "not_writable"
                         : w.error == roles::BAD_INDEX    ? "bad_index"
                         : w.error == roles::WRONG_NODE   ? "stale"
                                                          : err_code(w.error, st, "invalid", 400);
      if (w.error == roles::NOT_WRITABLE) st = 403;
      if (w.error == roles::WRONG_NODE) st = 409;
      return (*rep)(fail_(st, code, w.error ? w.error : "not sent", t));
    }
    const size_t i = idx < 0 ? 0 : size_t(idx);
    if (cs.menus == menus && e < cs.entries.size()) {
      auto &vals = cs.entries[e].p.values;
      if (vals.size() <= i) vals.resize(i + 1);
      vals[i] = w.read_back ? w.value_after : link::Bytes{};
    }
    if (own && current_(cs, gen)) hub_.cu_value(a, dev, reg, idx, w.read_back ? w.value_after : link::Bytes{});
    const bool match = w.read_back && proto::be_value(w.value_after.data(), w.value_after.size()) == value;
    Param shown;
    shown.values.assign(1, w.read_back ? w.value_after : link::Bytes{});
    if (cs.menus == menus && e < cs.entries.size()) shown.desc = cs.entries[e].p.desc;
    const std::string fields = "\"sent\":true,\"acked\":" + std::string(J::b(w.acked)) + ",\"read_back\":" +
                               J::b(w.read_back) + ",\"match\":" + J::b(match) + ",\"value\":" + values_json(shown);
    if (w.error) {
      int st = 502;
      const char *code = w.error == roles::REFUSED ? "device_refused" : err_code(w.error, st, "failed", 502);
      return (*rep)(fail_(st, code, w.error, t, fields));
    }
    (*rep)({200, "application/json", reply_(!w.read_back ? "not_read_back" : match ? "set" : "differs", fields, t)});
  }, now);
}

// ---------------- diagnostics and the dump

std::string Console::diag_json_(uint8_t reg, uint32_t now) const {
  const CuState &c = *cs_;
  const auto it = c.diag.find(reg);
  std::string s = "{\"page\":" + J::q(page_reg_name(reg)) + ",\"reg\":" + J::q(hex2(reg)) + ",\"read\":" +
                  J::b(it != c.diag.end());
  if (it == c.diag.end()) return s + "}";
  const Param &p = it->second;
  const link::Bytes v = p.values.empty() ? link::Bytes{} : p.values[0];
  int st;
  s += ",\"age_s\":" + J::num((now - c.diag_at.at(reg)) / 1000) + ",\"status\":" + J::num(p.status) + ",\"error\":" +
       (p.error ? J::q(err_code(p.error, st, "failed")) : "null") + ",\"hex\":" + J::q(link::hex(v, "")) + ",\"desc_hex\":" +
       J::q(p.desc.ok ? link::hex(p.desc.extra, "") : "");
  const bool ho = c.id_read && proto::classify_product(c.id.hw, c.id.fw) == proto::Product::HO7124;
  const std::string d = p.status == 0 ? decode_diag(reg, p, ho) : "";
  return s + (d.empty() ? "" : "," + d) + "}";
}

// GET cu/diag: the diagnostic pages as last read. No bus traffic.
void Console::diag_get_(const Request &, Reply reply, uint32_t now) {
  std::string pages;
  for (uint8_t reg : DIAG_REGS) pages += (pages.empty() ? "" : ",") + diag_json_(reg, now);
  reply({200, "application/json", reply_("ok", "\"stale\":" + std::string(J::b(cu_stale_())) + ",\"pages\":[" + pages + "]", now)});
}

// POST cu/diag?page=log|bluebus|io|hw: 04/DA, D0, D1 or D2 read (spec 8.2-8.5), with its descriptor where it has one.
void Console::diag_read_(const Request &r, Reply reply, uint32_t now) {
  const std::string pg = r.arg("page");
  uint8_t reg = 0;
  for (uint8_t x : DIAG_REGS)
    if (pg == page_reg_name(x)) reg = x;
  if (!reg) return reply(fail_(400, "args", "page: log, bluebus, io or hw", now));
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now)) return reply(out);
  auto rep = std::make_shared<Reply>(std::move(reply));
  cu_().read_param(a, 4, reg, [this, rep, reg, gen = cs_->gen](const Param &p) {
    const uint32_t t = core_.now();
    if (p.error) return (*rep)(bus_fail_(p.error, t));
    if (!cu_current_(gen)) return (*rep)(fail_(409, "stale", STALE, t));
    cs_->diag[reg] = p;
    cs_->diag_at[reg] = t;
    if (p.status) return (*rep)(fail_(502, "device_refused", "status " + hex2(p.status) + " (spec 4.3)", t, "\"page\":" + diag_json_(reg, t)));
    (*rep)({200, "application/json", reply_("ok", "\"page\":" + diag_json_(reg, t), t)});
  }, now);
}

// POST cu/selftest?confirm=DE: one SET of 04/DE with no data (spec 5.2), the power self-test; the unit holds it back
// while a manoeuvre runs. Its result is the selftest page (cu/diag). Service mode. Untested on hardware.
void Console::selftest_(const Request &r, Reply reply, uint32_t now) {
  if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
  if (r.arg("confirm") != "DE") return reply(fail_(400, "confirm", "the self-test needs confirm=DE (spec 5.2)", now));
  Response out;
  Addr a;
  if (!cu_ready_(out, a, now)) return reply(out);
  auto rep = std::make_shared<Reply>(std::move(reply));
  cu_().self_test(a, [this, rep](const roles::WriteResult &w) {
    const uint32_t t = core_.now();
    if (w.error == roles::REFUSED)
      return (*rep)(fail_(502, "device_refused", "status " + hex2(w.status) + " (spec 4.3)", t));
    if (w.error) return (*rep)(bus_fail_(w.error, t));
    (*rep)({200, "application/json", reply_("started", "\"status\":" + J::num(w.status), t)});
  }, now);
}

namespace {
// spec 5.3: what the power supply page reads; 08 is a trigger (never read)
const uint8_t PSU_REGS[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x09, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15};

// spec 5.3's lists, for 02 and 15
const char *psu_list(uint8_t reg, uint8_t v) {
  static const char *const STATUS[] = {"Idle", "Supplying", "Charging", "Charged"};
  static const char *const TYPE[] = {"Unconfigured", "PSS124", "PSS324", "PRS300", "PRS100"};
  if (reg == 0x02) return v < 4 ? STATUS[v] : nullptr;
  if (reg == 0x15) return v < 5 ? TYPE[v] : nullptr;
  return nullptr;
}
}  // namespace

// A power supply's registers as last read (spec 5.3): each with its value raw, and decoded where the spec or the
// descriptor says how; 12 and 13 raw only (their format is UNKNOWN).
static std::string psu_json(const Console::CuState &c, uint32_t now) {
  std::string rows;
  for (uint8_t reg : PSU_REGS) {
    const auto it = c.diag.find(reg);
    const char *name = proto::reg_name(0x11, reg);
    std::string row = "{\"reg\":" + J::q(hex2(reg)) + ",\"name\":" + J::q(name ? name : "") + ",\"read\":" +
                      J::b(it != c.diag.end());
    if (it != c.diag.end()) {
      const Param &p = it->second;
      const link::Bytes v = p.values.empty() ? link::Bytes{} : p.values[0];
      int st;
      std::string text;
      const char *listed = v.size() == 1 ? psu_list(reg, v[0]) : nullptr;
      if (reg == 0x12 || reg == 0x13 || v.empty()) {}
      else if (listed) text = listed;
      else if (p.desc.ok) text = proto::format_value(p.desc, v.data(), v.size());
      else if (v.size() <= 4) text = std::to_string(proto::be_value(v.data(), v.size()));
      row += ",\"age_s\":" + J::num((now - c.diag_at.at(reg)) / 1000) + ",\"status\":" + J::num(p.status) +
             ",\"error\":" + (p.error ? J::q(err_code(p.error, st, "failed")) : "null") + ",\"hex\":" +
             J::q(link::hex(v, "")) + ",\"text\":" + (text.empty() ? "null" : J::q(text)) + ",\"list\":" +
             (listed ? J::num(v[0]) : "null");
    }
    rows += (rows.empty() ? "" : ",") + row + "}";
  }
  return "\"addr\":" + J::addr(c.node) + ",\"regs\":[" + rows + "]";
}

// GET cu/psu?addr=: a power supply's registers as last read (spec 5.3). No bus traffic.
void Console::psu_get_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!r.has("addr")) return reply(fail_(400, "args", "addr: the power supply's address, four hex digits", now));
  CuState *c = menu_state_(r, out, now, false);
  if (!c) return reply(out);
  if (c->type != 0x11) return reply(fail_(409, "not_psu", "not a power supply (WHO 11, spec 5.3)", now));
  reply({200, "application/json", reply_("ok", psu_json(*c, now), now)});
}

// POST cu/psu?addr=: a power supply's registers read (spec 5.3), each with its descriptor, all but the trigger 08. A
// read: free.
void Console::psu_read_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!r.has("addr")) return reply(fail_(400, "args", "addr: the power supply's address, four hex digits", now));
  CuState *c = menu_state_(r, out, now, true);
  if (!c) return reply(out);
  if (c->type != 0x11) return reply(fail_(409, "not_psu", "not a power supply (WHO 11, spec 5.3)", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  auto left = std::make_shared<size_t>(sizeof PSU_REGS);
  for (uint8_t reg : PSU_REGS)
    cu_().read_param(c->node, 0x11, reg, [this, rep, left, c, reg, gen = c->gen, seen = c->seen](const Param &p) {
      const uint32_t t = core_.now();
      const bool current = current_(*c, gen) && seen_(c->node) == seen;  // the same node, read in the same connection
      if (current) {
        c->diag[reg] = p;
        c->diag_at[reg] = t;
      }
      if (--*left) return;
      if (!current) return (*rep)(fail_(409, "stale", STALE, t));
      (*rep)({200, "application/json", reply_("ok", psu_json(*c, t), t)});
    }, now);
}

// GET cu/dump[?addr=]: everything read so far as text, one line per value, for diffing. No bus traffic: POST cu/dump
// reads.
void Console::dump_get_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  const CuState *cp = r.has("addr") ? menu_state_(r, out, now, false) : cs_.get();
  if (!cp) return reply(out);
  const CuState &c = *cp;
  const bool cu = c.type == 0x04;
  // The receiver the remote pages show: its remote list as last read goes in its dump (spec 6.3)
  const bool remotes = c.known && c.node.same_node(rx_addr_()) && (listed_ || !rows_.empty());
  if (!c.known || (!c.id_read && !c.menu_read && !c.st_read && !remotes))
    return reply(fail_(409, "nothing_read", "nothing read yet: read everything first", now));
  std::string o;
  o.reserve(4096);
  if (stale_(c)) o += "# stale: " + std::string(STALE) + "\n";
  // A dump still running is a mixed snapshot too
  if (const auto &d = c.dump; d && (d->running || !d->failures.empty() || std::string(d->code) != "complete")) {
    std::string f;
    for (const auto &x : d->failures) f += (f.empty() ? "" : ", ") + x;
    o += "# the last read did not complete (" + std::string(d->running ? "running" : d->code) + ")" +
         (f.empty() ? "" : "; failed: " + f) + ": some values may be from earlier reads\n";
  }
  o += "# Gate Console dump: " + o_.name + ", " + (cu ? "control unit " : "device " + hex2(c.type) + " at ") +
       link::hex(&c.node.a, 1) + link::hex(&c.node.e, 1) + "\n";
  o += "# Reads skip secrets and registers whose read has side effects. The MAC (00/07) and product code (00/20) are\n"
       "# left out: the page shows them. The report can still hold private data, such as remote serial numbers.\n";
  if (c.id_read) {
    const auto &i = c.id;
    if (cu)
      o += "identity:\n  maker: " + i.maker + "\n  product: " + i.product + "\n  hardware: " + i.hw + "\n  firmware: " +
           i.fw + "\n  description: " + i.description + "\n  automation type: " + std::to_string(i.automation_type) +
           "\n  commands: " + link::hex(i.commands, " ") + "\n";
    else o += "identity:\n  product: " + i.product + "\n  hardware: " + i.hw + "\n  firmware: " + i.fw + "\n";
  }
  auto line = [&o](const Param &p, int idx, const link::Bytes &v) {
    const char *name = proto::reg_name(p.dev, p.reg);
    const std::string text = p.desc.ok ? proto::format_value(p.desc, v.data(), v.size()) : proto::ascii_or_hex(v.data(), v.size());
    const std::string hx = link::hex(v, "");
    o += "  " + hex2(p.dev) + "/" + hex2(p.reg) + (idx >= 0 ? "[" + std::to_string(idx) + "]" : "") + " " +
         (name ? name : "unnamed") + ": " + (text != hx ? text + "  # " + hx : hx) + "\n";
  };
  std::vector<const CuState::Entry *> order;
  for (const auto &e : c.entries)
    if (e.read) order.push_back(&e);
  std::sort(order.begin(), order.end(), [](const auto *x, const auto *y) { return x->reg != y->reg ? x->reg < y->reg : x < y; });
  for (int live = 0; live < 2; live++) {
    o += live ? "live:  # values that change during operation\n" : "settings:\n";
    for (const auto *e : order) {
      const Param &p = e->p;
      if (bool(proto::reg_flags(p.dev, e->reg) & proto::VOLATILE) != bool(live) || p.status || p.error) continue;
      const bool indexed = p.desc.ok && (p.desc.flags & 0x80) && p.desc.idx_count;
      for (size_t k = 0; k < p.values.size(); k++)
        if (!p.values[k].empty()) line(p, indexed ? int(k) : -1, p.values[k]);
    }
  }
  o += "not read:  # missing above does not mean removed from the device\n";
  for (const auto &e : c.entries) {
    const Param &p = e.p;
    const bool values = std::any_of(p.values.begin(), p.values.end(), [](const link::Bytes &v) { return !v.empty(); });
    if (e.read && !p.status && !p.error && values) continue;
    int st;
    o += "  " + hex2(c.dev) + "/" + hex2(e.reg) + ": " +
         (!e.read ? "not read" : p.error ? err_code(p.error, st, "failed") : p.status ? "status " + hex2(p.status)
          : p.no_read ? std::string("never read (side effects, a trigger or a secret)") : std::string("no value read")) + "\n";
  }
  if (cu) {
    o += "diagnostics:\n";
    if (c.st_read) o += "  04/01 status: " + link::hex(c.st.raw, " ") + "\n";
    for (const auto &d : c.diag)
      o += "  04/" + hex2(d.first) + ": " +
           (d.second.status || d.second.values.empty() ? "status " + hex2(d.second.status) : link::hex(d.second.values[0], " ")) +
           (d.second.desc.ok ? "  # descriptor extra " + link::hex(d.second.desc.extra, " ") : "") + "\n";
  }
  if (remotes) {
    o += std::string("remotes:  # 0A/25 records as last read (spec 6.3)") +
         (listed_ ? "" : "; the list may be incomplete or out of date") + "\n";
    for (const auto &x : rows_) {
      const proto::Remote &m = x.remote;
      char serial[8];
      snprintf(serial, sizeof serial, "%06X", unsigned(m.serial & 0x7FFFFF));
      o += "  0A/25[" + std::to_string(x.slot) + "]: " + link::hex(proto::make_record(m), "") + "  # serial " + serial +
           ", key " + std::to_string(m.key) + ", command " + std::to_string(m.cmd) + ", counter " +
           std::to_string(m.counter) + (m.serial & 0x800000 ? ", disabled" : "") + "\n";
    }
  }
  reply({200, "text/plain; charset=utf-8", std::move(o)});
}

}  // namespace bust4::console
