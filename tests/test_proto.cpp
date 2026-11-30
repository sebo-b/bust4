// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// proto: names, messages, descriptors, records, safety. Run: tests/run.sh
#include <cstring>
#include "bust4/proto/decode.h"
#include "bust4/proto/dep.h"
#include "bust4/proto/names.h"
#include "bust4/proto/product.h"
#include "bust4/proto/records.h"
#include "bust4/proto/safety.h"
#include "check.h"

using namespace bust4::proto;
using bust4::link::Addr;
using bust4::link::BROADCAST;
using bust4::link::DEP;
using bust4::link::DMP;
using bust4::link::hex;
using bust4::link::make_frame;
using bust4::link::ME;

static bool is(const char *a, const char *b) { return a && !strcmp(a, b); }
static Bytes h(const std::string &s) {
  Bytes b;
  CHECK(bust4::link::unhex(s, b));
  return b;
}
static Desc d(const Bytes &b) { return parse_desc(b.data(), b.size()); }

static void names() {
  CHECK(is(reg_name(4, 0x80), "Automatic close"));
  CHECK(is(reg_name(0x0A, 0x25), "Remote memory") && !reg_name(4, 0x04));  // 04/04 is Appendix B only
  CHECK(is(command_name(2), "Stop") && !command_name(0x41));
  CHECK(is(state_name(2), "Opening") && is(state_name(0x81), "Opened by photocell") && is(state_name(0x9C), "Running on mains"));
  CHECK(is(state_name(0x78), "Master/slave states (detail UNKNOWN)") && !state_name(0x79));
  CHECK(is(cause_name(0x16), "Edge sensor A, with halt") && is(cause_name(0x26), "Limit switch, NC") && is(cause_name(0x1F), "Loop 2"));
  CHECK(is(cause_name(0x0D), "Photo 1 II") && is(cause_name(0x69), "Radio command 5") && !cause_name(0x27));
  CHECK(is(flash_name(3), "Obstacle, force limiter") && !flash_name(12));
  CHECK(is(advanced_name(0x16), "Open phototest failure") && is(advanced_name(57), "Motor over temperature"));
  CHECK(is(list_label(0xF2, 0x21), "Halt") && is(list_label(0xF4, 7), "Electric lock 1") && is(list_label(0xF3, 3), "Open-Close-Open-Close"));
  CHECK(is(list_label(0xF5, 0x38), "Stand-by, internal Wi-Fi on") && is(list_label(1, 1), "On") && !list_label(0xF7, 1));
  CHECK(is(list_label(0xF4, 5), "Flashing light") && is(list_label(0xF4, 11), "Suction cup 1") && is(list_label(0xF4, 36), "Off during stand-by"));
  CHECK(is(unit_label(0x13), "Pulses") && is(unit_label(0xE2), "Diagnostic pages") && !unit_label(0x09));
  CHECK(is(automation_type_name(3), "Swing") && !automation_type_name(6));
  CHECK(state_moving(2) && state_moving(3) && !state_moving(0x83) && !state_moving(0x81) && !state_moving(4) && state_diagnostic(0x91) && !state_diagnostic(1));
  // spec 7.1: only the stopped states confirm a Stop
  int stopped = 0;
  for (int v = 0; v < 256; v++) stopped += state_stopped(uint8_t(v));
  CHECK(stopped == 11 && state_stopped(1) && state_stopped(7) && state_stopped(10) && state_stopped(13) && state_stopped(18));
  CHECK(!state_stopped(6) && !state_stopped(8) && !state_stopped(9) && !state_stopped(14) && !state_stopped(112) && !state_stopped(0x88));
}

static void messages() {
  // spec 4.4 table and indexed form
  CHECK(hex(make_frame({0, 3}, {0, 0x70}, DMP, dmp_get(4, 1))) == "55 0D 00 03 00 70 08 06 7D 04 01 99 00 00 9C 0D");
  CHECK(hex(make_frame({0, 3}, {0, 0x70}, DMP, dmp_set(4, 0x80, {1}))) == "55 0E 00 03 00 70 08 07 7C 04 80 A9 00 01 01 2D 0E");
  CHECK(hex(make_frame({0, 3}, {0, 0x70}, DMP, dmp_set_index(4, 0x24, 0, {0x14}))) == "55 0F 00 03 00 70 08 08 73 04 24 A9 00 02 00 14 9F 0F");
  CHECK(hex(dmp_get_index(4, 0x11, 1)) == "04 11 99 00 03 01 00 00" && hex(dmp_info(4, 8)) == "04 08 89 00 00");
  CHECK(hex(dmp_get(0, 0x10, 0x20, {4})) == "00 10 99 20 01 04");  // paged menu read from offset 20
  CHECK(hex(dmp_get(0x0A, 0x25, 0, {0x01, 0x02})) == "0A 25 99 00 02 01 02");
  // spec 3.1 example
  CHECK(hex(make_frame({0, 3}, {0, 0x70}, DEP, run_command(SENDER_TOOL, 3))) == "55 0C 00 03 00 70 01 05 77 01 82 03 64 E4 0C");
  auto r = h("55 11 00 70 00 03 08 0A 71 04 01 19 04 00 05 FF 00 00 E2 11");
  View v{r.data(), r.size()};
  CHECK(is_dmp(v) && dev(v) == 4 && reg(v) == 1 && op(v) == 0x19 && off(v) == 4 && status(v) == 0 && data_len(v) == 4 && data(v)[0] == 5 && !is_request(v));
}

static void events() {
  StateEvent e;
  auto f8 = h("55 10 FF 01 00 03 01 09 F5 04 02 91 19 00 00 03 00 8D 10");  // own capture: force limit, flash 3
  CHECK(parse_state_event({f8.data(), f8.size()}, e) && e.state == 0x91 && e.cause == 0x19 && e.flash == 3);
  auto f6 = make_frame(BROADCAST, {0, 3}, DEP, h("04 02 05 00 00 00"));
  CHECK(parse_state_event({f6.data(), f6.size()}, e) && e.state == 5 && e.cause == 0 && e.flash == 0);
  auto sb = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 02 A5 00 00 00 02 00 08 01 05"));  // stand-by form
  CHECK(parse_state_event({sb.data(), sb.size()}, e) && e.state == 0xA5 && e.flash == 2);
  MovementEvent m;
  auto mv = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 40 02 01 2C 00"));
  CHECK(parse_movement_event({mv.data(), mv.size()}, m) && m.state == 2 && m.position == 300);
  CHECK(!parse_movement_event({f8.data(), f8.size()}, m) && !parse_state_event({mv.data(), mv.size()}, e));
  KeyEvent k;
  auto k1 = h("55 0C 00 FF 00 0A 01 05 F1 0A 81 01 80 0A 0C");  // spec 3.6
  CHECK(parse_key_event({k1.data(), k1.size()}, k) && !k.mode2 && k.value == 1 && !k.released && !k.has_id);
  auto k2 = make_frame({0, 0xFF}, {0, 0x0A}, DEP, h("0A 82 05 80"));
  CHECK(parse_key_event({k2.data(), k2.size()}, k) && k.mode2 && k.value == 5);
  auto rel = make_frame({0, 0xFF}, {0, 0x0A}, DEP, h("0A 81 00 00"));
  CHECK(parse_key_event({rel.data(), rel.size()}, k) && k.released);
  auto lng = make_frame({0, 0xFF}, {0, 0x0A}, DEP, h("0A 81 01 80 00 12 34 56 00 01"));
  CHECK(parse_key_event({lng.data(), lng.size()}, k) && k.has_id && k.code == 0x123456 && k.round == 1);
  auto cmd = make_frame({0, 3}, ME, DEP, run_command(SENDER_TOOL, 2));
  CHECK(!parse_key_event({cmd.data(), cmd.size()}, k));

  // malformed payloads with valid checksums are not events
  auto st5 = make_frame(BROADCAST, {0, 3}, DEP, h("04 02 05 00 00"));
  CHECK(!parse_state_event({st5.data(), st5.size()}, e));
  auto mv5 = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 40 02 01 2C"));
  CHECK(!parse_movement_event({mv5.data(), mv5.size()}, m));
  for (const char *bad : {"0A 81 00 80", "0A 82 00 80", "0A 81 01 00", "0A 81 01 80 00", "0A 81 01 80 00 12 34 56 00"}) {
    auto kf = make_frame({0, 0xFF}, {0, 0x0A}, DEP, h(bad));
    CHECK(!parse_key_event({kf.data(), kf.size()}, k));
  }
  LearnReport lr;
  auto st = make_frame(ME, {0, 0x0A}, DMP, h("0A 26 41 08 F1 20 12 34 56 01 4B 00 00"));  // non-zero status
  auto shrt = make_frame(ME, {0, 0x0A}, DMP, h("0A 26 41 08 00 20 12 34 56 01 4B"));      // 6 data bytes, not 8
  CHECK(!parse_learn({st.data(), st.size()}, lr) && !parse_learn({shrt.data(), shrt.size()}, lr));

  // 83 and 84 in an event are not named as states 131/132 (spec 3.4)
  auto e83 = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 02 83 19 00 00 00 00"));
  CHECK(decode_frame(e83.data(), e83.size()) == "0003 > 00FF: CU state: ? 83 (state 131/132 or command + 80, unknown), by A bus command");
  auto m84 = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 40 84 01 2C 00"));
  CHECK(decode_frame(m84.data(), m84.size()) == "0003 > 00FF: CU moving: ? 84 (state 131/132 or command + 80, unknown) position 300");
  auto e81 = make_frame({0, 0xFF}, {0, 3}, DEP, h("04 02 81 0A 00 00 00 00"));
  CHECK(decode_frame(e81.data(), e81.size()) == "0003 > 00FF: CU state: Opened by photocell, by Photo");
}

static void records() {
  // spec 6.4 learn report -> record (synthetic serial)
  auto f = make_frame(ME, {0, 0x0A}, DMP, h("0A 26 41 08 00 20 12 34 56 01 4B 00 00"));
  LearnReport lr;
  CHECK(parse_learn({f.data(), f.size()}, lr) && lr.serial == 0x123456 && lr.key == 2 && lr.counter == 0x14B);
  Remote m;
  m.serial = lr.serial;
  m.counter = lr.counter;  // stored as Mode I: key 0
  CHECK(hex(make_record(m), "") == "563412004B010000");  // spec 6.3 example record
  auto rec = h("56 34 12 20 01 01 50 00");
  Remote r;
  CHECK(parse_record(rec.data(), rec.size(), r) && r.serial == 0x123456 && r.key == 2 && r.counter == 0x0101 && r.cmd == 5);
  CHECK(make_record(r) == rec);
  // bits not modelled survive a round trip: byte 6 low nibble (group), byte 7, byte 3 low nibble
  auto odd = h("56 34 12 27 01 01 51 40");
  CHECK(parse_record(odd.data(), 8, r) && r.cmd == 5 && r.key == 2 && make_record(r) == odd);
  r.counter = 2;
  CHECK(hex(make_record(r)) == "56 34 12 27 02 00 51 40");
  auto rec10 = h("56 34 12 20 01 01 51 40 0C 03");
  Remote r10;
  CHECK(parse_record(rec10.data(), 10, r10) && r10.protocol == 12 && r10.model == 3 && r10.len == 10 && make_record(r10) == rec10);
  CHECK(!parse_record(rec10.data(), 9, r) && !parse_record(rec10.data(), 7, r) && !parse_record(rec10.data(), 11, r));
  CHECK(slot_empty(h("FF FF FF FF FF FF FF FF").data(), 8) && slot_empty(h("00 00 00 00 00 00 00 00").data(), 8));
  CHECK(!slot_empty(rec.data(), 8) && !slot_empty(rec10.data(), 10) && slot_empty(h("56 34 12 20 01 01 50 00 FF FF").data(), 10));
}

static void descriptors() {
  // 04/24 is the spec 4.5 example; the others are made up in the shape a HO7124 answers INFO
  auto a = d(h("01 00 0b 81 02 00 32 01"));  // 04/24
  CHECK(a.kind == Kind::RANGE && a.idx_count == 2 && a.min == 0 && a.max == 50 && a.step == 1);
  CHECK(!validate(a, 20) && validate(a, 51));
  auto p = d(h("02 00 13 81 02 00 00 07 d0 00 01"));  // like 04/12: indexed, 2 bytes, pulses
  CHECK(p.min == 0 && p.max == 2000 && !validate(p, 180));  // a small value, which skipping the index count would refuse
  auto t = d(h("04 00 04 01 00 00 00 32 00 03 0d 40 00 00 00 32"));  // like 04/B1: 4 bytes, step 50
  CHECK(t.min == 50 && t.max == 200000 && t.step == 50 && validate(t, 75) && !validate(t, 1500));
  auto sb = d(h("02 00 11 01 00 14 02 58 00 05"));  // like 04/8D: seconds, step 5
  CHECK(sb.min == 20 && sb.max == 600 && !validate(sb, 600) && validate(sb, 22));
  auto q = d(h("01 00 11 11 02 28 01 00 0a"));  // like 04/31: 0.2-4 s, divide by 10
  uint8_t v13 = 13;
  CHECK(q.scale == 10 && format_value(q, &v13, 1) == "1.3 s");
  auto o = d(h("01 00 01 41 02 00 01"));  // on/off
  uint8_t one = 1;
  CHECK(o.kind == Kind::LIST && format_value(o, &one, 1) == "On" && validate(o, 2) && !validate(o, 1));
  const Desc tr = d(h("01 80 00 01"));
  CHECK(tr.kind == Kind::TRIGGER && !validate(tr, 1) && validate(tr, 0) && validate(tr, 2));  // SET 01 only (spec 5.2)
  CHECK(d(h("01 82 00 01")).kind == Kind::TRIGGER);  // clear (spec 4.5)
  for (const char *t : {"01 81 00 01", "01 83 00 01", "01 FF 00 01"}) {  // diagnostic, unlisted: read-only, not triggers
    const Desc x = d(h(t));
    CHECK(x.ok && x.kind == Kind::RAW && x.read_only && validate(x, 1));
  }
  CHECK(d(h("08 03 07 01")).kind == Kind::TEXT);
  auto g = d(h("01 81 e1 41 0e 03 05 00 00 0e 31 0a 00 00 08 0c 11 00 00"));  // made-up extra bytes, kept as they are
  CHECK(g.kind == Kind::DIAG && g.unit == 0xE1 && g.extra.size() == 15 && g.extra[0] == 0x0E);
  // an indexed one with a 2-byte index count (flags & 3, spec 4.5): both count bytes skipped
  auto g2 = d(h("01 81 e1 82 00 03 0e 31"));
  CHECK(g2.kind == Kind::DIAG && g2.idx_count == 3 && g2.extra == h("0e 31"));
  auto pct = d(h("01 00 0A 01 00 64 05"));  // spec 4.5 example, 04/34
  uint8_t v25 = 25;
  CHECK(pct.max == 100 && pct.step == 5 && !validate(pct, 25) && validate(pct, 26) && format_value(pct, &v25, 1) == "25 %");

  // B1: by-index list, the wire value is the position, on any list
  Desc idx = d({1, 0, 0xF3, 0x41, 2, 1, 3});
  uint8_t three = 3;
  CHECK(idx.by_index() && format_value(idx, &one, 1) == list_label(0xF3, 3) && !validate(idx, 1) && validate(idx, 3) && validate(idx, 2));
  CHECK(format_value(idx, &three, 1) == "0x03");
  Desc key = d({1, 0, 0xF3, 0x61, 2, 1, 3});
  CHECK(!key.by_index() && !validate(key, 3) && validate(key, 2) && format_value(key, &three, 1) == list_label(0xF3, 3));
  Desc out = d({1, 0, 0xF4, 0x41, 3, 0x0E, 0x0D, 0x01});  // made-up sliding unit: output list by index
  CHECK(format_value(out, &one, 1) == "Red light" && list_text(out, 2) == "Gate-open indicator (SCA)" && list_text(out, 3).empty());
  // B2: string list, checked before the type 03 branch
  Desc st = d({1, 3, 8, 0x41, 2, 'A', 0, 'B', 0});
  CHECK(st.kind == Kind::LIST && st.items.size() == 2 && format_value(st, &one, 1) == "B" && !validate(st, 1) && validate(st, 2));
  CHECK(d({8, 3, 8, 0x61, 2, 'A', 0, 'B', 0}).kind == Kind::TEXT);
  // Secret, diagnostic and execute types before any list (spec 4.5): never a list editor; clear keeps its delete list
  // (Appendix A, 04/0C)
  CHECK(d({1, 0x0E, 8, 0x41, 2, 'A', 0, 'B', 0}).kind == Kind::TEXT && d({1, 0x0F, 0xF3, 0x41, 2, 1, 3}).kind == Kind::TEXT);
  const Desc dl = d({1, 0x81, 0xF4, 0x41, 2, 1, 3}), ex = d({1, 0x80, 0xF3, 0x41, 2, 1, 3});
  CHECK(dl.read_only && dl.kind == Kind::RAW && ex.kind == Kind::TRIGGER && validate(ex, 3) && !validate(ex, 1));
  CHECK(d({1, 0x9A, 0xF3, 0x41, 2, 1, 3}).read_only && d({1, 0x82, 0xF7, 0x41, 2, 0, 0x7D}).kind == Kind::LIST);
  // a label's bytes that are not printable ASCII come as \xHH: the text goes into JSON and dumps
  CHECK(d({1, 0, 8, 0x41, 1, 'A', 0xFF, '\n', '"', 0x7F, 0}).labels == std::vector<std::string>{"A\\xFF\\x0A\"\\x7F"});  // key: the wire carries the string, not a position
  // B3: virtual position
  Desc vp = d({2, 0x25, 0x14, 1, 0, 0, 0xFF, 0xFF, 0, 0x18});
  const uint8_t raw[] = {0x05, 0xDC};
  CHECK(vp.scale == 0 && format_value(vp, raw, 2) == "1500 m");
  Desc nr = vp;
  apply_ratio(nr, 0);
  CHECK(format_value(nr, raw, 2) == "1500");  // no ratio read: a number, and no unit that would lie
  apply_ratio(vp, 1000);
  CHECK(format_value(vp, raw, 2) == "1.5 m" && !validate(vp, 1512) && validate(vp, 1500));  // writes and their steps stay raw
  // a type-25 key list keeps its key flag: still the values, not list positions
  Desc kl = d({1, 0x25, 0x00, 0x61, 0x03, 0x10, 0x20, 0x30});
  apply_ratio(kl, 1);
  CHECK(kl.kind == Kind::LIST && !validate(kl, 0x20) && validate(kl, 1));
  // B4: 1-byte position
  uint8_t deg = 0x2D;
  CHECK(format_value(d({1, 0, 0x17, 1, 0, 0x5A, 1}), &deg, 1) == "45 deg");
  // B5: formats no known unit uses: shown raw, never written
  // (the last: an array with no index, which cannot be addressed, spec 4.4)
  for (const Bytes &b : {Bytes{0x81, 0, 4, 1, 0, 1, 1}, Bytes{2, 0, 0xF3, 0x41, 1, 0, 1}, Bytes{1, 0, 4, 0x82, 0, 2, 0, 9, 1},
                         Bytes{1, 0, 4, 0x02, 0, 9, 1}, Bytes{1, 0, 0x11, 0x81, 0, 0, 0xFA, 1}}) {
    Desc u = d(b);
    CHECK(u.ok && u.read_only && u.kind == Kind::RAW && !u.idx_count && !(u.flags & 0x80) && validate(u, 0));
  }
  // B6: other units
  uint8_t neg = 0xFE, bits = 0x05;
  CHECK(format_value(d({1, 0, 5, 1, 0x80, 0x7F, 1}), &neg, 1) == "-2" && validate(d({1, 0, 5, 1, 0x80, 0x7F, 1}), 1));
  CHECK(format_value(d({1, 0, 2, 1, 0, 0xFF, 1}), &bits, 1) == "00000101");
  CHECK(format_value(d({1, 0, 3, 1, 0, 0xFF, 1}), &neg, 1) == "0xFE");
  const uint8_t p12[] = {0, 180};
  CHECK(format_value(d({2, 0, 0x13, 0x81, 2, 0, 0, 7, 0xD0, 0, 1}), p12, 2) == "180 pulses");
  // a list unit the spec gives no values for: still shown, as hex
  uint8_t four = 4;
  CHECK(format_value(d({1, 0, 0xF7, 0x61, 2, 1, 4}), &four, 1) == "0x04");
  // a string list of 2-byte values: the whole value is the position, not its low byte
  const Desc wide = d(h("02 00 08 41 02 41 00 42 00"));
  const uint8_t w1[] = {0x00, 0x01}, w257[] = {0x01, 0x01};
  CHECK(wide.by_index() && format_value(wide, w1, 2) == "B" && format_value(wide, w257, 2) == "0x0101");
  // a divided scale shows as many decimals as it takes to tell raw values apart (scale 1000: 1.234, 1.235)
  const Desc milli = d({2, 0, 0x11, 0x11, 0, 0, 0xFF, 0xFF, 0, 1, 0x03, 0xE8});
  const uint8_t r1234[] = {0x04, 0xD2}, r1235[] = {0x04, 0xD3}, r1500[] = {0x05, 0xDC};
  CHECK(format_value(milli, r1234, 2) == "1.234 s" && format_value(milli, r1235, 2) == "1.235 s" &&
        format_value(milli, r1500, 2) == "1.5 s");
  CHECK(!slot_empty(nullptr, 0));  // nothing read is no empty slot
  CHECK(ascii_or_hex(h("50 4F 50 00").data(), 4) == "POP" && ascii_or_hex(h("01 02").data(), 2) == "01 02");
  CHECK(!d({1, 0, 4}).ok && validate(Desc{}, 0));
  CHECK(!d({1, 0, 0x0B, 0x81}).ok && !d({2, 0, 0x13, 0x82, 0}).ok && d({1, 0, 0x0B, 0x81, 0}).ok);  // index count missing: malformed (spec 4.5)
  CHECK(!d({1, 0, 0x0B, 0x80}).ok && !d({1, 0, 0x0B, 0x80, 0}).ok);  // indexed with a zero-width count: malformed
  // lists whose bytes do not match their declared count: read-only, nothing may be written
  for (const Bytes &b : {h("01 03 08 41 01 41 00 42 00"), h("01 03 08 41 01 41"), h("01 03 08 41 02 41 00 42"),
                         h("01 00 F3 41 03 01 03"), h("01 00 F3 41 01 01 03"), h("01 00 F3 41")}) {
    Desc u = d(b);
    CHECK(u.ok && u.read_only && u.kind == Kind::RAW && u.items.empty() && u.labels.empty());
    for (uint32_t v : {0u, 1u, 3u}) CHECK(validate(u, v));
  }
  // a value shorter than the descriptor's size is not a number
  const uint8_t half[] = {0x00, 0x8D};
  CHECK(format_value(d({4, 0, 0x13, 1, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 1}), half, 2) == "00 8D (2 of 4 bytes)");
  // 64-bit scaling: 0x80000000 x 2 does not wrap on a 32-bit long
  Desc big = d({4, 0, 4, 0x21, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 1, 0, 2});
  const uint8_t v80[] = {0x80, 0, 0, 0};
  CHECK(big.scale == 2 && format_value(big, v80, 4) == "4294967296");
  const uint8_t vmin[] = {0x80, 0, 0, 0};
  CHECK(format_value(d({4, 0, 5, 1, 0x80, 0, 0, 0, 0x7F, 0xFF, 0xFF, 0xFF, 0, 0, 0, 1}), vmin, 4) == "-2147483648");
}

static void decode_with_lookup() {
  // the caller's descriptor formats a value, indexed or not
  Desc pos = d({2, 0, 0x13, 0x81, 2, 0, 0, 7, 0xD0, 0, 1});
  DescLookup look = [&](Addr, uint8_t dv, uint8_t rg) { return dv == 4 && rg == 0x11 ? &pos : nullptr; };
  auto f = h("55 10 50 90 00 03 08 09 C2 04 11 19 03 00 00 00 8D 82 10");  // own capture
  CHECK(decode_frame(f.data(), f.size(), look) == "0003 > 5090: 04/11 Current position[0]: 141 pulses");
  CHECK(decode_frame(f.data(), f.size()) == "0003 > 5090: 04/11 Current position: 00 00 8D");
  CHECK(decode_frame(f.data(), f.size() - 1).empty());
}

static void safety() {
  auto get = make_frame({0, 3}, ME, DMP, dmp_get(4, 0x80));
  auto set = make_frame({0, 3}, ME, DMP, dmp_set(4, 0x80, {1}));
  auto stop = make_frame({0, 3}, ME, DEP, run_command(SENDER_TOOL, 2));
  CHECK(!never_send(stop.data(), stop.size()) && is_stop(stop.data(), stop.size()));
  CHECK(is_stop(h("55 0C 00 03 50 90 01 05 C7 01 82 02 64 E5 0C").data(), 15));  // own capture: a Stop
  // nothing else counts as the Stop
  for (const char *m : {"0A 82 02 80", "0A 81 02 80", "02 82 02 64", "01 C1 02 64", "01 82 02", "01 82 02 64 00", "01 82 02 00"}) {
    auto f = make_frame({0, 0xFF}, {0, 0x0A}, DEP, h(m));
    CHECK(!is_stop(f.data(), f.size()) && !never_send(f.data(), f.size()));
  }
  // the floor refuses only its classes: ordinary reads, writes and commands are the caller's policy
  CHECK(!never_send(get.data(), get.size()) && !never_send(set.data(), set.size()));
  auto info = make_frame({0, 3}, ME, DMP, dmp_info(4, 0x80));
  CHECK(!never_send(info.data(), info.size()));
  auto boot = make_frame(BROADCAST, ME, DMP, dmp_set(0, 0xF0, {}));
  auto boot_get = make_frame(BROADCAST, ME, DMP, dmp_get(0, 0xF0));
  CHECK(never_send(boot.data(), boot.size()) && never_send(boot_get.data(), boot_get.size()));
  CHECK(never_send(h("F0 05 FF FF 00 70 02 77").data(), 8));  // spec 10.2 Identify
  auto min_close = make_frame({0, 3}, ME, DMP, dmp_set_index(4, 0x13, 1, {0, 0}));
  auto live_pos = make_frame({0, 3}, ME, DMP, dmp_set_index(4, 0x11, 0, {0, 0}));
  CHECK(never_send(min_close.data(), min_close.size()) && never_send(live_pos.data(), live_pos.size()));
  // the protected class is lifted on request, the absolute class never
  CHECK(!never_send(min_close.data(), min_close.size(), true) && !never_send(live_pos.data(), live_pos.size(), true));
  CHECK(never_send(boot.data(), boot.size(), true) && never_send(boot_get.data(), boot_get.size(), true));
  auto get13 = make_frame({0, 3}, ME, DMP, dmp_get_index(4, 0x13, 0));
  auto get11 = make_frame({0, 3}, ME, DMP, dmp_get_index(4, 0x11, 0));
  CHECK(!never_send(get13.data(), get13.size()) && !never_send(get11.data(), get11.size()));  // reading them stays free
  auto badcrc = set;
  badcrc[10] ^= 1;
  CHECK(never_send(badcrc.data(), badcrc.size()) && never_send(set.data(), 0) && never_send(Bytes(70, 0x55).data(), 70));
  // DMP messages too short or whose length byte lies (spec 4.2)
  auto tiny = make_frame({0, 3}, ME, DMP, h("04 11 A9"));
  auto liar = make_frame({0, 3}, ME, DMP, h("04 80 99 00 03"));
  auto liar2 = make_frame({0, 3}, ME, DMP, h("04 80 A9 00 01 01 02"));
  CHECK(never_send(tiny.data(), tiny.size()) && never_send(liar.data(), liar.size()) && never_send(liar2.data(), liar2.size()));
  auto reply = h("55 11 00 70 00 03 08 0A 71 04 01 19 04 00 05 FF 00 00 E2 11");  // a reply's fifth byte is the status
  CHECK(!never_send(reply.data(), reply.size()));
  // PROTO is the whole byte (spec 2.2: 01, 08); the floor still checks an undefined 18 or 88 as DMP
  for (uint8_t p : {0x18, 0x88}) {
    auto odd = make_frame(BROADCAST, ME, p, dmp_get(0, 0xF0));
    const View ov{odd.data(), odd.size()};
    CHECK(!is_dmp(ov) && ov.proto() == p && never_send(odd.data(), odd.size(), true));
  }
  auto odd_dep = make_frame({0, 3}, ME, 0x11, run_command(SENDER_TOOL, 2));
  CHECK(!is_stop(odd_dep.data(), odd_dep.size()));

  // reg_flags: spec DANGER rows and the hand table
  CHECK(reg_flags(4, 0x0B) & DANGER && reg_flags(0x0A, 0x20) & DANGER && reg_flags(0, 0xF0) & DANGER);
  CHECK(reg_flags(4, 0x0F) & DANGER && reg_flags(0x0A, 0x10) & DANGER && reg_flags(0, 0x01) & DANGER);  // tool policy, from the spec descriptions (safety.cpp)
  CHECK(reg_flags(4, 0x2F) == (DANGER | NEVER_READ) && reg_flags(4, 0x04) == DANGER);
  CHECK(reg_flags(0, 0x13) == SECRET && reg_flags(0, 0x14) == SECRET && reg_flags(0x0A, 0x10) == (DANGER | SECRET));
  for (uint8_t r : {0x31, 0x32, 0x33, 0x34, 0x35}) CHECK(reg_flags(0x0A, r) == (SECRET | NEVER_SHOWN));  // spec 6.5
  // a key's value is never decoded, whoever asks (spec 6.5): the reply to GET 0A/33, and a SET of it
  {
    const Bytes rep = make_frame({0x00, 0x70}, {0x00, 0x0A}, DMP, {0x0A, 0x33, 0x19, 0x02, 0x00, 0x6B, 0x2E});
    const Bytes set = make_frame({0x00, 0x0A}, {0x00, 0x70}, DMP, {0x0A, 0x33, 0xA9, 0x00, 0x02, 0x6B, 0x2E});
    const std::string a = decode_frame(rep.data(), rep.size()), b = decode_frame(set.data(), set.size());
    CHECK(a.find("(hidden)") != std::string::npos && a.find("6B") == std::string::npos && a.find("27438") == std::string::npos);
    CHECK(b.find("(hidden)") != std::string::npos && b.find("6B") == std::string::npos);
    const Bytes pin = make_frame({0x00, 0x70}, {0x00, 0x0A}, DMP, {0x0A, 0x10, 0x19, 0x04, 0x00, 0, 0, 0x30, 0x39});
    CHECK(decode_frame(pin.data(), pin.size()).find("(hidden)") == std::string::npos);  // the PIN: hidden by the caller
  }
  CHECK(reg_flags(4, 0xDA) == VOLATILE && reg_flags(4, 0x11) == (DANGER | VOLATILE));
  CHECK(reg_flags(4, 0x80) == 0 && reg_flags(0x11, 0x14) == 0);
  // spec 8.1: FD = bit 1 clear, positions lost
  CHECK(!ho7124_status_flags(0xFD).positions_valid && ho7124_status_flags(0xFD).no_search && ho7124_status_flags(0xFD).parameters_ok);
  CHECK(ho7124_status_flags(0x02).positions_valid && !ho7124_status_flags(0x02).no_search && !ho7124_status_flags(0xF7).no_search);
  CHECK(reg_flags(0, 0x10) == NO_SWEEP && reg_flags(0x0A, 0x25) == NO_SWEEP && reg_flags(0x0A, 0x26) == NEVER_READ);
  CHECK(is(config_bit_name(9), "Block enrolment by old-and-new remote key sequence near the receiver") && !config_bit_name(5));
  // spec 5.1: every row, the hardware version without regard to case, "starts with" only where the table says it
  CHECK(classify_product("625D2a", "CMA99z") == Product::HO7124);
  CHECK(classify_product("625d2a", "CMA") == Product::HO7124 && classify_product("625D2A", "CMA-SIM") == Product::HO7124);
  CHECK(classify_product("625ar00", "CM06") == Product::HO7124_OLDER_FIRMWARE);
  CHECK(classify_product("625AR01", "CM08") == Product::HO7124_OLDER_FIRMWARE);
  CHECK(classify_product("625ar00", "CM12") == Product::HO7124_OLDER_FIRMWARE);
  CHECK(classify_product("625ar01", "CM13") == Product::HO7124_OLDER_FIRMWARE);
  CHECK(classify_product("625ar00", "CM09D") == Product::SPOP7124);
  // near misses: exact strings unless the table says "starts with", and the hardware version has to be one of the two
  CHECK(classify_product("625ar02", "CM06") == Product::OTHER && classify_product("625ar02", "CM09D") == Product::OTHER);
  CHECK(classify_product("625ar00", "CM09") == Product::OTHER && classify_product("625ar00", "CM09DX") == Product::OTHER);
  CHECK(classify_product("625d2a", "CM06") == Product::OTHER && classify_product("625d2a", "cma00") == Product::OTHER);
  CHECK(classify_product("625ar00", "CMA99z") == Product::OTHER && classify_product("", "") == Product::OTHER);
  CHECK(!strcmp(product_name(Product::HO7124), "ho7124") && !strcmp(product_name(Product::HO7124_OLDER_FIRMWARE), "ho7124_old"));
  CHECK(!strcmp(product_name(Product::SPOP7124), "spop7124") && !strcmp(product_name(Product::OTHER), "other"));
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "--reg-flags")) {  // the safety table, for the config-side parity check
    static const char *const N[] = {"DANGER", "NEVER_READ", "VOLATILE", "SECRET", "NO_SWEEP", "NEVER_SHOWN"};
    for (int d : {0x00, 0x04, 0x0A, 0x11})
      for (int r = 0; r < 256; r++) {
        const uint8_t f = reg_flags(uint8_t(d), uint8_t(r));
        if (!f) continue;
        std::cout << std::hex << d << " " << r << std::dec;
        for (int b = 0; b < 6; b++)
          if (f & (1 << b)) std::cout << " " << N[b];
        std::cout << "\n";
      }
    return 0;
  }
  names();
  messages();
  events();
  records();
  descriptors();
  decode_with_lookup();
  safety();
  std::cout << "test_proto: " << checks << " checks passed\n";
}
