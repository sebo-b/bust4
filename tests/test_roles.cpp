// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// roles: the control-unit client, the receiver client, the key tracker and the control-unit emulator, against the
// simulator on a fake clock. Run: tests/run.sh
#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include "bust4/proto/names.h"
#include "bust4/proto/safety.h"
#include "bust4/roles/cu.h"
#include "bust4/roles/emulator.h"
#include "bust4/roles/keys.h"
#include "bust4/roles/oxi.h"
#include "check.h"
#include "sim.h"

using namespace bust4;
using namespace bust4::roles;
using link::Bytes;
using link::View;
using sim::CU;
using sim::RX;
using transport::AllowList;
using transport::Result;

namespace {

// A bus on a fake clock with the simulator on the far side. Frames leave the moment poll_tx hands them out and come back
// as echo, as on a single wire.
struct Rig {
  sim::Sim s;
  transport::Bus bus;
  uint32_t t = 1000;
  std::vector<Bytes> sent;
  std::vector<Bytes> inject;  // delivered to the bus on the next step
  std::function<bool(const Bytes &)> on_tx;  // false: the simulator never hears the frame
  std::function<bool(const Bytes &)> on_rx;  // false: the simulator's frame is lost
  bool echo = true;                          // false: separate TX and RX lines, our frames never come back
  std::vector<std::function<void(char, const uint8_t *, size_t, uint32_t)>> taps;
  std::vector<std::function<void(uint32_t)>> ticks;
  explicit Rig(const sim::Fixture &cu = sim::swing(), link::Addr me = link::ME) : s(cu), bus(me) {
    s.inject_truncated = false;
    bus.set_tap([this](char d, const uint8_t *f, size_t n, uint32_t now) {
      for (auto &fn : taps) fn(d, f, n, now);
    });
  }
  void deliver(const Bytes &f) {
    Bytes b{0};
    b.insert(b.end(), f.begin(), f.end());
    bus.feed(b.data(), b.size(), t);
  }
  void step() {
    t++;
    s.tick(t);
    Bytes f;
    while (s.poll(t, f))
      if (!on_rx || on_rx(f)) deliver(f);
    auto in = std::move(inject);
    inject.clear();
    for (auto &i : in) deliver(i);
    bus.tick(t);
    for (auto &fn : ticks) fn(t);
    if (bus.poll_tx(t, f)) {
      sent.push_back(f);
      bus.sent(t);
      if (echo) deliver(f);
      if (!on_tx || on_tx(f)) {
        Bytes b{0};
        b.insert(b.end(), f.begin(), f.end());
        s.feed(b.data(), b.size(), t);
      }
    }
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) step();
  }
  // Steps until done is true, at most max_ms.
  bool until(const bool &done, uint32_t max_ms = 120000) {
    for (uint32_t i = 0; i < max_ms && !done; i++) step();
    return done;
  }
  std::vector<std::string> hex_sent() const {
    std::vector<std::string> h;
    for (auto &f : sent) h.push_back(link::hex(f));
    return h;
  }
  int count(uint8_t dev, uint8_t reg, uint8_t op) const {
    int c = 0;
    for (auto &f : sent) {
      View v{f.data(), f.size()};
      c += proto::is_dmp(v) && proto::dev(v) == dev && proto::reg(v) == reg && proto::op(v) == op;
    }
    return c;
  }
};

// Everything the clients may do here: commands, SETs of the swing fixture's registers and the receiver's, its secrets.
const AllowList ALL({0x01, 0x03, 0x04, 0x05}, {{4, 0x80}, {4, 0x81}, {4, 0x24}, {4, 0x0C}, {4, 0x12}, {4, 0x21},
                                               {0x0A, 0x25}, {0x0A, 0x26}, {0x0A, 0x40}, {0x0A, 0x10}, {4, 0x0F}},
                    {{0x0A, 0x10}, {0x0A, 0x31}, {0x0A, 0x32}, {0x0A, 0x33}, {0x0A, 0x34}, {0x0A, 0x35}});

template<typename T> struct Got {
  bool done = false;
  T v;
  std::function<void(const T &)> cb() {
    return [this](const T &x) {
      CHECK(!done);  // exactly one report
      done = true;
      v = x;
    };
  }
};

const Param *find(const Node &n, uint8_t dev, uint8_t reg) {
  for (auto &p : n.params)
    if (p.dev == dev && p.reg == reg) return &p;
  return nullptr;
}

Node walked(Rig &g, CuClient &cu) {
  Got<Node> w;
  cu.walk(CU, w.cb(), g.t);
  CHECK(g.until(w.done, 600000));
  return w.v;
}

}  // namespace

// ---------------- exact frames of each operation, as the cited spec sections lay them out

static void frames_cu() {
  Rig g;
  CuClient cu(g.bus, ALL);
  // The command list first: INFO 04/08 (spec 4.5).
  bool listed = false;
  cu.commands(CU, [&](const char *e) { listed = !e; }, g.t);
  CHECK(g.until(listed) && g.hex_sent() == std::vector<std::string>{"55 0D 00 03 50 90 08 06 CD 04 08 89 00 00 85 0D"});
  g.sent.clear();
  // Run command: <sender 01> 82 <command> <validity 64> from our address (spec 3.1), and the exact Stop (spec 3.2).
  CHECK(cu.command(CU, 0x03, nullptr, g.t));
  g.run(100);
  CHECK(cu.stop(CU, nullptr, g.t));
  g.run(100);
  CHECK(g.hex_sent() == (std::vector<std::string>{"55 0C 00 03 50 90 01 05 C7 01 82 03 64 E4 0C",
                                                  "55 0C 00 03 50 90 01 05 C7 01 82 02 64 E5 0C"}));
  // WHO to everyone (spec 4.5, 5.1).
  g.sent.clear();
  Got<Discovery> d;
  cu.discover(d.cb(), g.t);
  CHECK(g.until(d.done) && g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 00 04 99 00 00 9D 0D"});
  // Menu (spec 4.6): page 0, then from offset 28, data 04 on every page. INFO of an item (spec 4.5).
  g.sent.clear();
  Node n = walked(g, cu);
  auto h = g.hex_sent();
  // The identity first, in this order: 00/08 09 0A 0B 0C 20 07, 04/00, INFO 04/08, 04/10; then the menu.
  const uint8_t order[][3] = {{0, 0x08, 0x99}, {0, 0x09, 0x99}, {0, 0x0A, 0x99}, {0, 0x0B, 0x99}, {0, 0x0C, 0x99}, {0, 0x20, 0x99},
                              {0, 0x07, 0x99}, {4, 0x00, 0x99}, {4, 0x08, 0x89}, {4, 0x10, 0x99}, {0, 0x10, 0x99}};
  for (size_t i = 0; i < sizeof order / sizeof *order; i++) {
    View v{g.sent[i].data(), g.sent[i].size()};
    CHECK(proto::dev(v) == order[i][0] && proto::reg(v) == order[i][1] && proto::op(v) == order[i][2] && v.to() == CU);
  }
  auto has = [&](const char *f) { return std::find(h.begin(), h.end(), f) != h.end(); };
  CHECK(has("55 0E 00 03 50 90 08 07 CC 00 10 99 00 01 04 8C 0E") && has("55 0E 00 03 50 90 08 07 CC 00 10 99 1C 01 04 90 0E"));
  CHECK(has("55 0D 00 03 50 90 08 06 CD 04 80 89 00 00 0D 0D") && has("55 0D 00 03 50 90 08 06 CD 04 80 99 00 00 1D 0D"));
  // Indexed read (spec 4.4): <idx> 00 00.
  CHECK(has("55 10 00 03 50 90 08 09 C2 04 24 99 00 03 00 00 00 BA 10") && has("55 10 00 03 50 90 08 09 C2 04 24 99 00 03 01 00 00 BB 10"));
  // Status: 04/01 (spec 8.1); positions: 04/11 per index (spec 4.4), the walk already has the descriptor.
  g.sent.clear();
  Got<Status> st;
  Got<Positions> ps;
  cu.status(CU, st.cb(), g.t);
  cu.positions(CU, ps.cb(), g.t);
  CHECK(g.until(ps.done) && g.hex_sent() == (std::vector<std::string>{"55 0D 00 03 50 90 08 06 CD 04 01 99 00 00 9C 0D",
                                                                       "55 10 00 03 50 90 08 09 C2 04 11 99 00 03 00 00 00 8F 10",
                                                                       "55 10 00 03 50 90 08 09 C2 04 11 99 00 03 01 00 00 8E 10"}));
  // Indexed write: <idx> <value> (spec 4.4), then the read-back of that index alone.
  g.sent.clear();
  Got<WriteResult> w;
  cu.write_param(CU, *find(n, 4, 0x24), 1, 25, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.sent && w.v.acked && !w.v.error && w.v.value_after == Bytes{25});
  CHECK(g.hex_sent() == (std::vector<std::string>{"55 0F 00 03 50 90 08 08 C3 04 24 A9 00 02 01 19 93 0F",
                                                  "55 10 00 03 50 90 08 09 C2 04 24 99 00 03 01 00 00 BB 10"}));
  // The menu alone (spec 4.6): both pages.
  g.sent.clear();
  bool menu_done = false;
  Bytes menu;
  cu.menu(CU, [&](const char *e, const Bytes &m) { menu_done = !e; menu = m; }, g.t);
  CHECK(g.until(menu_done) && menu == sim::swing().menu && g.sent.size() == 2);
}

static void frames_oxi() {
  {
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
    // Slot read: GET 0A/25 <n hi> <n lo> (spec 6.3).
    Got<Slot> s;
    rx.read_slot(5, s.cb(), g.t);
    CHECK(g.until(s.done) && g.hex_sent() == std::vector<std::string>{"55 0F 00 0A 50 90 08 08 CA 0A 25 99 00 02 00 05 B1 0F"});
    // Slot write to a numbered slot, read back (spec 6.3). Mode II, channel 2, command 5, counter 7.
    g.sent.clear();
    Got<Written> w;
    rx.store({0x56, 0x34, 0x12, 0x20, 0x07, 0x00, 0x50, 0x00}, 1, w.cb(), g.t);
    CHECK(g.until(w.done) && w.v.acked && w.v.slot == 1 && !w.v.error);
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 17 00 0A 50 90 08 10 D2 0A 25 A9 00 0A 00 01 56 34 12 20 07 00 50 00 8A 17",
                                                    "55 0F 00 0A 50 90 08 08 CA 0A 25 99 00 02 00 01 B5 0F"}));
    // Erase: the slot read again, then FF x 8 (spec 6.3), then read back; an empty slot or another remote's record is
    // not written.
    g.sent.clear();
    Got<Written> none, other, e;
    rx.erase(3, -1, none.cb(), g.t);
    rx.erase(1, 0x123457, other.cb(), g.t);
    rx.erase(1, 0x123456, e.cb(), g.t);
    CHECK(g.until(e.done) && e.v.acked && e.v.sent && e.v.read_back && !e.v.error && none.v.error && other.v.error == CHANGED &&
          g.count(0x0A, 0x25, proto::OP_SET) == 1);
    const std::vector<std::string> sent = g.hex_sent();
    CHECK(sent.size() == 5 &&
          sent[3] == link::hex(link::make_frame(RX, link::ME, link::DMP,
                                                proto::dmp_set(0x0A, 0x25, {0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}))) &&
          sent[4] == "55 0F 00 0A 50 90 08 08 CA 0A 25 99 00 02 00 01 B5 0F");
    // Learn (spec 6.4): arm 64, again after 10 s, 00 at the end.
    g.sent.clear();
    Got<LearnEnd> l;
    rx.learn(15000, nullptr, l.cb(), g.t);
    CHECK(g.until(l.done) && l.v.stopped && !l.v.error);
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 0E 00 0A 50 90 08 07 C5 0A 26 A9 00 01 64 E0 0E",
                                                    "55 0E 00 0A 50 90 08 07 C5 0A 26 A9 00 01 64 E0 0E",
                                                    "55 0E 00 0A 50 90 08 07 C5 0A 26 A9 00 01 00 84 0E"}));
    // Configuration word (spec 6.6): read, write with bit 9 cleared, read back.
    g.sent.clear();
    Got<ConfigWritten> c;
    rx.set_config_bit(9, true, c.cb(), g.t);
    CHECK(g.until(c.done) && c.v.match && c.v.word == 0xFDFD);
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 0D 00 0A 50 90 08 06 C4 0A 40 99 00 00 D3 0D",
                                                    "55 0F 00 0A 50 90 08 08 CA 0A 40 A9 00 02 FD FD E1 0F",
                                                    "55 0D 00 0A 50 90 08 06 C4 0A 40 99 00 00 D3 0D"}));
    // PIN (spec 6.5): big-endian (12345 is 00 00 30 39), then bit 8 of 0A/40 cleared, then both read back. Bit 9 set back first.
    Got<ConfigWritten> c2;
    rx.set_config_bit(9, false, c2.cb(), g.t);
    CHECK(g.until(c2.done) && c2.v.word == 0xFFFD);
    g.sent.clear();
    Got<PinWritten> p;
    rx.set_pin(12345, true, p.cb(), g.t);
    CHECK(g.until(p.done) && p.v.verified && p.v.word == 0xFEFD && !p.v.error);
    // the PIN read back before PIN management goes on
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 11 00 0A 50 90 08 0A C8 0A 10 A9 00 04 00 00 30 39 BE 11",
                                                    "55 0D 00 0A 50 90 08 06 C4 0A 10 99 00 00 83 0D",
                                                    "55 0D 00 0A 50 90 08 06 C4 0A 40 99 00 00 D3 0D",
                                                    "55 0F 00 0A 50 90 08 08 CA 0A 40 A9 00 02 FE FD E2 0F",
                                                    "55 0D 00 0A 50 90 08 06 C4 0A 10 99 00 00 83 0D",
                                                    "55 0D 00 0A 50 90 08 06 C4 0A 40 99 00 00 D3 0D"}));
    // Clear: PIN management off first, then the PIN, then both read back
    g.sent.clear();
    Got<PinWritten> c0;
    rx.set_pin(0, true, c0.cb(), g.t);
    CHECK(g.until(c0.done) && c0.v.verified && c0.v.clear && c0.v.word == 0xFFFD && !c0.v.error);
    std::vector<std::string> regs;
    for (auto &f : g.sent) regs.push_back(link::hex(&f[9], 3));
    CHECK(regs == (std::vector<std::string>{"0A 40 99", "0A 40 A9", "0A 40 99", "0A 10 A9", "0A 10 99", "0A 40 99"}));
    CHECK(g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0, 0}));
  }
  {
    // The spec's own examples, from address 00 70: first free (spec 6.3), then disabling the record in slot 1 (spec 9.5).
    Rig g(sim::swing(), {0x00, 0x70});
    OxiClient rx(g.bus, RX, ALL);
    Got<Written> w;
    rx.store({0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00}, FIRST_FREE, w.cb(), g.t);
    CHECK(g.until(w.done) && w.v.acked && w.v.slot < 0);
    Got<Written> off;
    rx.set_enabled(1, 0x123456, false, off.cb(), g.t);
    CHECK(g.until(off.done) && off.v.changed && off.v.acked && !memcmp(g.s.slot(1), off.v.record.data(), 8));
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 17 00 0A 00 70 08 10 62 0A 25 A9 00 0A FF FF 56 34 12 00 4B 01 00 00 B6 17",
                                                    "55 0F 00 0A 00 70 08 08 7A 0A 25 99 00 02 00 01 B5 0F",
                                                    "55 17 00 0A 00 70 08 10 62 0A 25 A9 00 0A 00 01 56 34 92 00 4B 01 00 00 37 17",
                                                    "55 0F 00 0A 00 70 08 08 7A 0A 25 99 00 02 00 01 B5 0F"}));  // read back
    CHECK(off.v.read_back && !off.v.error && off.v.after == off.v.record);
    Got<Written> again, on;
    rx.set_enabled(1, 0x123456, false, again.cb(), g.t);  // already disabled: a read, no write
    rx.set_enabled(1, -1, true, on.cb(), g.t);
    CHECK(g.until(on.done) && !again.v.changed && on.v.changed && g.s.slot(1)[2] == 0x12 && g.count(0x0A, 0x25, proto::OP_SET) == 3);
    // A serial named: no write when the slot holds another remote (the disable bit ignored)
    Got<Written> other, same;
    rx.set_enabled(1, 0x123457, false, other.cb(), g.t);
    rx.set_enabled(1, 0x923456, false, same.cb(), g.t);
    CHECK(g.until(same.done) && other.v.error == CHANGED && !other.v.changed && same.v.changed && !same.v.error);
    CHECK(g.count(0x0A, 0x25, proto::OP_SET) == 4);
  }
  {
    // A record from typed fields: the spec's Mode I example, serial 123456, counter 331 (spec 6.3), and Mode II
    // channel 2 with command 5 (spec 6.7); no record for a key and command pair the spec does not define
    CHECK(remote_record(0x123456, 0, 331, 0) == (Bytes{0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00}));
    CHECK(remote_record(0x123456, 2, 7, 5) == (Bytes{0x56, 0x34, 0x12, 0x20, 0x07, 0x00, 0x50, 0x00}));
    for (const auto &[key, cmd] : std::vector<std::pair<uint8_t, uint8_t>>{{0, 1}, {1, 0}, {3, 1}, {8, 1}, {2, 16}, {4, 0}})
      CHECK(remote_record(0x123456, key, 7, cmd).empty());
    CHECK(remote_record(0x1000000, 0, 7, 0).empty() && remote_record(0, 0, 0, 0).empty() && remote_record(0, 0, 1, 0).size() == 8);
    // The spec's example written to slot 1 of an empty receiver: read first, written, read back
    Rig g(sim::swing(), {0x00, 0x70});
    OxiClient rx(g.bus, RX, ALL);
    Got<Written> w;
    rx.store_empty(1, remote_record(0x123456, 0, 331, 0), w.cb(), g.t);
    CHECK(g.until(w.done) && !w.v.error && w.v.changed && w.v.read_back && w.v.slot == 1);
    CHECK(g.hex_sent() == (std::vector<std::string>{"55 0F 00 0A 00 70 08 08 7A 0A 25 99 00 02 00 01 B5 0F",
                                                    "55 17 00 0A 00 70 08 10 62 0A 25 A9 00 0A 00 01 56 34 12 00 4B 01 00 00 B7 17",
                                                    "55 0F 00 0A 00 70 08 08 7A 0A 25 99 00 02 00 01 B5 0F"}));
    // A slot that holds a record now, a slot the receiver does not have: read, nothing written
    Got<Written> used, none, bad;
    rx.store_empty(1, remote_record(0x123457, 0, 1, 0), used.cb(), g.t);
    rx.store_empty(SLOT_COUNT, remote_record(0x123457, 0, 1, 0), none.cb(), g.t);
    rx.store_empty(2, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, bad.cb(), g.t);
    CHECK(g.until(bad.done) && used.v.error == NOT_EMPTY && none.v.error && bad.v.error && !used.v.sent && !bad.v.sent);
    CHECK(g.count(0x0A, 0x25, proto::OP_SET) == 1);
    // Edit: the slot read again, key, command and counter changed, the rest kept (the disable bit too), read back
    Got<Written> odd;
    rx.store({0x56, 0x34, 0x92, 0x00, 0x4B, 0x01, 0x00, 0x05}, 1, odd.cb(), g.t);  // disabled, byte 7 not 0
    CHECK(g.until(odd.done) && !odd.v.error);
    Got<Written> e;
    rx.edit(1, 0x123456, 4, 9, 400, e.cb(), g.t);
    CHECK(g.until(e.done) && !e.v.error && e.v.changed && e.v.read_back);
    CHECK(Bytes(g.s.slot(1), g.s.slot(1) + 8) == (Bytes{0x56, 0x34, 0x92, 0x40, 0x90, 0x01, 0x90, 0x05}));
    // the same values again: a read, no write; another remote, a pair the spec does not define, an empty slot: no write
    Got<Written> same, other, pair, empty;
    rx.edit(1, 0x123456, 4, 9, 400, same.cb(), g.t);
    rx.edit(1, 0x123457, 0, 0, 400, other.cb(), g.t);
    rx.edit(1, 0x123456, 0, 3, 400, pair.cb(), g.t);
    rx.edit(5, -1, 0, 0, 400, empty.cb(), g.t);
    CHECK(g.until(empty.done) && !same.v.error && !same.v.changed && other.v.error == CHANGED && pair.v.error && empty.v.error);
    CHECK(g.count(0x0A, 0x25, proto::OP_SET) == 3);
  }
}

static void frames_emulator() {
  Rig g(sim::swing(), CU);
  g.s.cu_present = false;
  g.s.rx_search = true;
  Emulator em(g.bus);
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
  g.ticks.push_back([&](uint32_t now) { em.tick(now); });
  em.start(g.t);
  em.set_state(0x05, g.t);
  g.run(30000);
  // Type reply to the asker, then the state event in the 6-byte form to FF FF (spec 6.10, 3.4).
  // The probe first: GET 04/00 to FF FF from the tool address 50 90 (spec 4.5, 2.3).
  CHECK(g.hex_sent() == (std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D",
                                                  "55 0E FF FF 00 03 01 07 05 04 02 05 00 00 00 03 0E",
                                                  "55 0E 00 0A 00 03 08 07 06 04 00 19 01 00 03 1F 0E",
                                                  "55 0E FF FF 00 03 01 07 05 04 02 05 00 00 00 03 0E"}));
}

// ---------------- control-unit client

static void cu_client() {
  for (const sim::Fixture *fx : {&sim::swing(), &sim::sliding(), &sim::barrier()}) {
    Rig g(*fx);
    CuClient cu(g.bus, ALL);
    std::vector<std::pair<link::Addr, proto::StateEvent>> events;
    int moves = 0;
    cu.on_state = [&](link::Addr a, const proto::StateEvent &e) { events.push_back({a, e}); };
    cu.on_movement = [&](link::Addr, const proto::MovementEvent &) { moves++; };
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });

    Got<Discovery> d;
    cu.discover(d.cb(), g.t);
    CHECK(g.until(d.done) && !d.v.error && d.v.nodes.size() == 2);
    for (auto &n : d.v.nodes) CHECK((n.addr == CU && n.type == 4) || (n.addr == RX && n.type == 0x0A));

    Got<Identity> id;
    cu.identity(CU, id.cb(), g.t);
    CHECK(g.until(id.done) && !id.v.error && id.v.maker == "SIM" && id.v.product.rfind("SIM-", 0) == 0 && id.v.mac == "00000001");
    CHECK(id.v.automation_type == g.s.value(4, 0)[0] && std::count(id.v.commands.begin(), id.v.commands.end(), 0x03));

    Node n = walked(g, cu);
    CHECK(n.complete && n.identity.product == id.v.product && !n.params.empty());
    const Param *p80 = find(n, 4, 0x80);
    CHECK(p80 && p80->in_menu && p80->writable && !p80->confirm && p80->path == "Installation" && p80->desc.ok);
    CHECK(p80->status == 0 && p80->values.size() == 1 && p80->values[0] == g.s.value(4, 0x80));
    const Param *p11 = find(n, 4, 0x11);
    CHECK(p11 && !p11->writable && p11->desc.ok);
    CHECK(!find(n, 0, 0x13) && !find(n, 0, 0x14));  // passwords are never read

    Got<Status> st;
    cu.status(CU, st.cb(), g.t);
    CHECK(g.until(st.done) && !st.v.error && st.v.state == 5 && st.v.flags == 0xFF && !st.v.modular && !st.v.has_modules);
    Got<Positions> ps;
    cu.positions(CU, ps.cb(), g.t);
    CHECK(g.until(ps.done) && !ps.v.error && ps.v.values.size() == (p11->desc.idx_count ? p11->desc.idx_count : 1u));
    CHECK(ps.v.desc.ok && ps.v.desc.size == p11->desc.size && ps.v.desc.max == p11->desc.max);

    // Validation against the descriptor, before anything is sent (spec 4.4, 9.1).
    const size_t before = g.sent.size();
    Got<WriteResult> bad1, bad2, bad3;
    cu.write_param(CU, *p80, -1, 2, false, bad1.cb(), g.t);  // on/off: 0 or 1
    cu.write_param(CU, *p80, 0, 1, false, bad2.cb(), g.t);   // no indexes
    cu.write_param(CU, *p11, -1, 0, true, bad3.cb(), g.t);   // never written
    CHECK(g.until(bad3.done) && bad1.v.error && !bad1.v.acked && bad2.v.error == BAD_INDEX && bad3.v.error == NOT_WRITABLE);
    CHECK(g.sent.size() == before);

    Got<WriteResult> ok;
    const uint8_t want = g.s.value(4, 0x80)[0] ^ 1;
    cu.write_param(CU, *p80, -1, want, false, ok.cb(), g.t);
    CHECK(g.until(ok.done) && ok.v.acked && ok.v.read_back && ok.v.value_after == Bytes{want} && g.s.value(4, 0x80) == Bytes{want});

    // Commands: listed ones go, others are refused.
    Got<Result> unlisted;
    CHECK(!cu.command(CU, 0x99, [&](const Result &r) { unlisted.done = true; unlisted.v = r; }, g.t));
    CHECK(unlisted.done && unlisted.v.error == NOT_LISTED);
    CHECK(cu.command(CU, 0x03, nullptr, g.t));
    g.run(7000);
    CHECK(g.s.state() == 4 && moves >= 10);
    bool opening = false, open = false;
    for (auto &e : events) {
      opening |= e.second.state == 2 && e.first == CU;
      open |= e.second.state == 4;
    }
    CHECK(opening && open);  // events to FF 01 and to us alike (spec 3.4)
    Got<Status> st2;
    cu.status(CU, st2.cb(), g.t);
    CHECK(g.until(st2.done) && st2.v.state == 4);
    Got<Positions> ps2;
    cu.positions(CU, ps2.cb(), g.t);
    CHECK(g.until(ps2.done) && !ps2.v.error);
    const Bytes max = g.s.value(4, 0x12);
    CHECK(ps2.v.values[0].raw == proto::be_value(max.data(), max.size()));
    if (fx == &sim::sliding()) CHECK(ps2.v.values[0].text == "5.0 m");  // type 25 through the 04/10 ratio of 100
    if (fx == &sim::barrier()) CHECK(ps2.v.values[0].text == "90 deg");  // a 1-byte position
    if (fx == &sim::swing()) CHECK(ps2.v.values[1].text == "900 pulses");  // per leaf, 2 bytes
    CHECK(g.s.bootloader_hits == 0 && g.s.delete_hits == 0);
  }
}

static void cu_walk_details() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Node n = walked(g, cu);
  CHECK(n.complete);
  const Param *p31 = find(n, 4, 0x31);
  CHECK(p31 && proto::format_value(p31->desc, p31->values[0].data(), 1) == "0.5 s");  // 5, divided by 10
  const Param *p24 = find(n, 4, 0x24);
  CHECK(p24 && p24->values.size() == 2 && p24->path == "Installation" && p24->desc.idx_count == 2);
  const Param *p0c = find(n, 4, 0x0C), *pb4 = find(n, 4, 0xB4);
  CHECK(p0c && p0c->confirm && p0c->no_read && p0c->values.empty() && pb4 && pb4->confirm);  // menu actions, triggers
  // An execute descriptor no table names is a trigger: never read, by the walk or on request (spec 4.5)
  auto gets = [&g](uint8_t reg) {
    return std::count_if(g.sent.begin(), g.sent.end(), [reg](const Bytes &f) {
      View v{f.data(), f.size()};
      return proto::is_dmp(v) && proto::dev(v) == 4 && proto::reg(v) == reg && proto::op(v) == proto::OP_GET;
    });
  };
  Got<Param> raa;
  cu.read_param(CU, 4, 0xAA, raa.cb(), g.t);
  CHECK(g.until(raa.done) && !raa.v.error && raa.v.desc.type == 0x80 && raa.v.no_read && raa.v.confirm &&
        raa.v.values.empty() && gets(0xAA) == 0);
  // A trigger confirmed but not offered for editing; a dangerous write needs confirmation.
  Got<WriteResult> w;
  cu.write_param(CU, *p0c, -1, 0x7D, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.error == NEEDS_CONFIRM && g.s.delete_hits == 0);
  // read_param: from the walk's descriptor, and for a register no walk saw.
  Got<Param> r;
  cu.read_param(CU, 4, 0x81, r.cb(), g.t);
  CHECK(g.until(r.done) && r.v.status == 0 && r.v.values[0] == g.s.value(4, 0x81) && r.v.in_menu);
  Rig g2;
  CuClient fresh(g2.bus, ALL);
  Got<Param> r2;
  fresh.read_param(CU, 4, 0x24, r2.cb(), g2.t);
  CHECK(g2.until(r2.done) && r2.v.desc.idx_count == 2 && r2.v.values.size() == 2 && r2.v.writable && !r2.v.in_menu);
}

// Frames of one kind, by DMP op (or run for replies) and dev/reg.
static bool is(const Bytes &f, uint8_t dev, uint8_t reg, uint8_t op) {
  View v{f.data(), f.size()};
  return proto::is_dmp(v) && proto::dev(v) == dev && proto::reg(v) == reg && proto::op(v) == op;
}
static bool is_info(const Bytes &f, uint8_t dev, uint8_t reg) { return is(f, dev, reg, proto::OP_INFO); }
static Bytes ack(const Bytes &req, uint8_t status) {  // the SET acknowledgement for a request, with this status
  View v{req.data(), req.size()};
  return link::make_frame(v.from(), v.to(), link::DMP, {proto::dev(v), proto::reg(v), 0x29, 0, status});
}

// The walk reads no value whose descriptor it could not read: no answer, FD, or a malformed one: too short, or an
// indexed one without its index count (spec 4.3, 4.5). A malformed one is a failed read; read_param after the walk asks
// again and sends no GET either.
static Bytes bad_info(int c) {
  return c == 1 ? Bytes{4, 0x81, 0x09, 0, 0xFD} : c == 2 ? Bytes{4, 0x81, 0x09, 2, 0, 1, 0} : Bytes{4, 0x81, 0x09, 4, 0, 1, 0, 0x0B, 0x81};
}
// A register the spec gives a format for answers INFO with F0: read. A short status-0 INFO on it is malformed as on
// any other (spec 4.3, 4.5).
static void no_desc_f0() {
  for (int c = 0; c < 3; c++) {
    Rig g;
    CuClient cu(g.bus, ALL);
    g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x00, 0x09); };
    g.on_tx = [&](const Bytes &f) {
      if (is_info(f, 4, 0x00))
        g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, c == 1 ? Bytes{4, 0, 0x09, 2, 0, 1, 0} : c == 2 ? Bytes{4, 0, 0x09, 2, 0xF0, 1, 0} : Bytes{4, 0, 0x09, 0, 0xF0}));
      return true;
    };
    Got<Param> r;
    cu.read_param(CU, 4, 0x00, r.cb(), g.t);
    CHECK(g.until(r.done) && g.count(4, 0x00, proto::OP_GET) == (c ? 0 : 1));
    CHECK(c ? r.v.error == BAD_INFO : !r.v.error && !r.v.values.empty());
  }
  // A malformed INFO the walk cached leaves nothing behind: its type (here one never read) does not stop the GET an F0
  // answer allows on the next read
  {
    Rig g;
    CuClient cu(g.bus, ALL);
    int infos = 0;
    g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x81, 0x09); };
    g.on_tx = [&](const Bytes &f) {
      if (is_info(f, 4, 0x81))
        g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, infos++ == 0 ? Bytes{4, 0x81, 0x09, 4, 0, 1, 0x0E, 0x0B, 0x81}
                                                                                 : Bytes{4, 0x81, 0x09, 0, 0xF0}));
      return true;
    };
    Node n = walked(g, cu);
    const Param *w = find(n, 4, 0x81);
    CHECK(w && w->error == BAD_INFO && g.count(4, 0x81, proto::OP_GET) == 0);
    Got<Param> r;
    cu.read_param(CU, 4, 0x81, r.cb(), g.t);
    CHECK(g.until(r.done) && !r.v.error && g.count(4, 0x81, proto::OP_INFO) == 2 && g.count(4, 0x81, proto::OP_GET) == 1 && r.v.values.size() == 1);
  }
}
static void walk_no_blind_get() {
  for (int c = 0; c < 4; c++) {
    Rig g;
    CuClient cu(g.bus, ALL);
    g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x81, 0x09) && !is(f, 4, 0x81, 0x08); };  // the sim's INFO reply lost
    g.on_tx = [&](const Bytes &f) {
      if (c > 0 && is_info(f, 4, 0x81)) g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, bad_info(c)));
      return true;
    };
    Node n = walked(g, cu);
    const Param *p = find(n, 4, 0x81);
    CHECK(p && g.count(4, 0x81, proto::OP_INFO) >= 1 && g.count(4, 0x81, proto::OP_GET) == 0 && p->values.empty());
    CHECK(c < 2 || (p->error == BAD_INFO && !p->desc.ok));
    CHECK(g.count(4, 0x80, proto::OP_GET) == 1);  // the others as before
    const int infos = g.count(4, 0x81, proto::OP_INFO);
    Got<Param> r;
    cu.read_param(CU, 4, 0x81, r.cb(), g.t);
    CHECK(g.until(r.done) && r.v.values.empty() && g.count(4, 0x81, proto::OP_GET) == 0);
    CHECK(g.count(4, 0x81, proto::OP_INFO) > infos && (r.v.error || r.v.status) && r.v.in_menu);
  }
  // read_param the same: FD or a malformed INFO, no GET, and not a success
  for (int c = 1; c < 4; c++) {
    Rig g;
    CuClient cu(g.bus, ALL);
    g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x81, 0x09) && !is(f, 4, 0x81, 0x08); };
    g.on_tx = [&](const Bytes &f) {
      if (is_info(f, 4, 0x81)) g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, bad_info(c)));
      return true;
    };
    Got<Param> r;
    cu.read_param(CU, 4, 0x81, r.cb(), g.t);
    CHECK(g.until(r.done) && r.v.values.empty() && g.count(4, 0x81, proto::OP_GET) == 0);
    CHECK(c == 1 ? r.v.status == 0xFD : r.v.error == BAD_INFO);
  }
}

// A unit that acts on a SET and still answers F2 (spec 4.3): refused, and the read-back shows the change.
static void refused_write_reads_back() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Node n = walked(g, cu);
  g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x81, 0x29); };
  g.on_tx = [&](const Bytes &f) {
    if (is(f, 4, 0x81, proto::OP_SET)) g.inject.push_back(ack(f, 0xF2));
    return true;  // it acts
  };
  Got<WriteResult> w;
  cu.write_param(CU, *find(n, 4, 0x81), -1, 61, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.error == REFUSED && w.v.acked && w.v.status == 0xF2 && w.v.read_back && w.v.value_after == Bytes{61});
}

// A lost acknowledgement: the SET went once and is never repeated; the outcome is unknown, so it is read back.
static void no_replay() {
  Rig g;
  CuClient cu(g.bus, ALL);
  OxiClient rx(g.bus, RX, ALL);
  Node n = walked(g, cu);
  g.on_rx = [](const Bytes &f) {
    View v{f.data(), f.size()};
    return !(proto::is_dmp(v) && (proto::op(v) & proto::F_SET));
  };
  Got<WriteResult> w;
  const int gets = g.count(4, 0x81, proto::OP_GET);
  cu.write_param(CU, *find(n, 4, 0x81), -1, 30, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.error == transport::NO_ACK && w.v.sent && !w.v.acked);
  CHECK(w.v.read_back && w.v.value_after == Bytes{30} && !w.v.read_error);  // the unit took it
  CHECK(g.count(4, 0x81, proto::OP_SET) == 1 && g.count(4, 0x81, proto::OP_GET) == gets + 1);
  Got<Written> s;
  rx.store({0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00}, FIRST_FREE, s.cb(), g.t);
  CHECK(g.until(s.done) && s.v.error == transport::NO_ACK && g.count(0x0A, 0x25, proto::OP_SET) == 1);
  CHECK(g.s.slots_used() == 2);  // it was stored all the same
}

// The menu's first page answered only by a stale final page from an older exchange: a failed walk, not a short menu.
static void late_pages() {
  Rig g;
  CuClient cu(g.bus, ALL);
  g.on_tx = [&](const Bytes &f) {
    View v{f.data(), f.size()};
    if (is(f, 0, 0x10, proto::OP_GET) && proto::off(v) == 0) {
      g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, {0, 0x10, 0x19, 148, 0, 0x31, 0xD0, 0x31, 0xD1, 0, 0, 0, 0}));
      return false;
    }
    return true;
  };
  Node n = walked(g, cu);
  CHECK(!n.complete && n.params.empty());
  // a refused menu (status FD, spec 4.3) is no menu either, not an empty one
  Rig h;
  CuClient c2(h.bus, ALL);
  h.on_tx = [&](const Bytes &f) {
    if (!is(f, 0, 0x10, proto::OP_GET)) return true;
    h.inject.push_back(link::make_frame(link::ME, CU, link::DMP, {0, 0x10, 0x19, 0, 0xFD}));
    return false;
  };
  Node m = walked(h, c2);
  CHECK(!m.complete && m.params.empty());
}

static void cancelled_cu() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Got<Node> w;
  Got<Status> st;
  const OpId wid = cu.walk(CU, w.cb(), g.t);
  const OpId sid = cu.status(CU, st.cb(), g.t);
  cu.cancel(sid);  // waiting: reported at once, nothing sent for it
  CHECK(st.done && st.v.error == transport::CANCELLED);
  g.run(500);
  CHECK(!w.done);  // mid-walk
  cu.cancel(wid);
  CHECK(g.until(w.done, 2000) && !w.v.complete);
  const size_t n = g.sent.size();
  g.run(2000);
  CHECK(g.sent.size() == n);  // nothing more goes out
}

// ---------------- receiver client

static void oxi_client() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { rx.tap(d, f, n, now); });
  g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
  int seen = 0;
  Got<SlotScan> scan;
  rx.read_slots(0, 19, [&](const Slot &s) { seen += !s.error; }, scan.cb(), g.t);
  CHECK(g.until(scan.done) && scan.v.read == 20 && !scan.v.unread && seen == 20);
  Got<Slot> s0;
  rx.read_slot(0, s0.cb(), g.t);
  CHECK(g.until(s0.done) && !s0.v.empty && s0.v.remote.serial == 0x000101 && s0.v.remote.counter == 5 && s0.v.record.size() == 8);
  // First free: the receiver picks the slot (spec 6.3).
  Got<Written> st;
  rx.store({0x56, 0x34, 0x12, 0x00, 0x07, 0x00, 0x00, 0x00}, FIRST_FREE, st.cb(), g.t);
  CHECK(g.until(st.done) && !st.v.error && st.v.acked && g.s.slots_used() == 2);
  Got<Slot> s1;
  rx.read_slot(1, s1.cb(), g.t);
  CHECK(g.until(s1.done) && s1.v.remote.serial == 0x123456);
  Got<Written> er;
  rx.erase(1, 0x123456, er.cb(), g.t);
  CHECK(g.until(er.done) && er.v.acked && g.s.slots_used() == 1);
  // Learn, then build the record to store: Mode II command 3 for the reported key, or Mode I (spec 6.3, 6.4).
  std::vector<proto::LearnReport> reports;
  Got<LearnEnd> l;
  const OpId lid = rx.learn(60000, [&](const proto::LearnReport &r) { reports.push_back(r); }, l.cb(), g.t);
  g.run(6000);
  CHECK(!l.done && reports.size() == 3 && reports[0].serial == g.s.learn_serial && reports[0].key == 2);
  rx.cancel(lid);
  CHECK(g.until(l.done) && l.v.stopped && !g.s.learning());
  const Bytes rec = record_from_learn(reports[0], 3);
  CHECK(rec == (Bytes{0x0C, 0x0B, 0x0A, 0x20, 0x10, 0x00, 0x30, 0x00}));
  CHECK(record_from_learn(reports[0], 0) == (Bytes{0x0C, 0x0B, 0x0A, 0x00, 0x10, 0x00, 0x00, 0x00}));
  // Mode II takes a single channel only, 1, 2 or 4 (spec 6.3); Mode I any
  for (uint8_t key : {0, 3, 8, 15}) {
    proto::LearnReport odd = reports[0];
    odd.key = key;
    CHECK(record_from_learn(odd, 3).empty() && record_from_learn(odd, 0).size() == 8);
  }
  proto::LearnReport four = reports[0];
  four.key = 4;
  CHECK(record_from_learn(four, 1).size() == 8);
  // Configuration word, active low (spec 6.6).
  Got<Config> c;
  rx.read_config(c.cb(), g.t, ConfigRead::WORD_PIN);
  CHECK(g.until(c.done) && c.v.word == 0xFFFD && c.v.active(1) && !c.v.active(9));
  Got<ConfigWritten> b8, b5;
  rx.set_config_bit(8, true, b8.cb(), g.t);
  rx.set_config_bit(5, true, b5.cb(), g.t);
  CHECK(g.until(b5.done) && b8.v.error && b5.v.error && !g.count(0x0A, 0x40, proto::OP_SET));
  // 40, then the PIN: only through a policy that lists it.
  CHECK(c.v.has_pin && c.v.pin == 0);
  Rig g2;
  const AllowList plain({}, {{0x0A, 0x25}});
  OxiClient rx2(g2.bus, RX, plain);
  Got<Config> none;
  rx2.read_config(none.cb(), g2.t, ConfigRead::WORD_PIN);
  CHECK(g2.until(none.done) && !none.v.error && !none.v.has_pin);
  // the word and 0A/41; no secret: neither the PIN nor the keys and certificates
  CHECK(g2.sent.size() == 2 && g2.count(0x0A, 0x40, proto::OP_GET) == 1 && g2.count(0x0A, 0x41, proto::OP_GET) == 1);
  CHECK(none.v.coding == 0x5E && none.v.keys[1] == KeyState::UNKNOWN && none.v.certs[0] == KeyState::UNKNOWN);
  Got<Config> word;
  rx2.read_config(word.cb(), g2.t, ConfigRead::WORD);  // the word alone
  CHECK(g2.until(word.done) && !word.v.error && word.v.word == 0xFFFD && g2.sent.size() == 3 && word.v.coding == -1);
  std::vector<uint8_t> order;
  for (auto &f : g.sent) {
    View v{f.data(), f.size()};
    if (proto::op(v) == proto::OP_GET && proto::reg(v) != 0x25) order.push_back(proto::reg(v));
  }
  // with the policy's secret GETs: the PIN, the coding type, the certificates and keys, reduced to set or unset (spec 6.5)
  CHECK(order == (std::vector<uint8_t>{0x40, 0x10, 0x41, 0x31, 0x32, 0x33, 0x34, 0x35}));
  CHECK(c.v.certs[0] == KeyState::SET && c.v.certs[1] == KeyState::UNSET && c.v.certs[3] == KeyState::UNSET);
  CHECK(c.v.keys[0] == KeyState::UNSET && c.v.keys[1] == KeyState::SET && c.v.keys[2] == KeyState::UNSET && c.v.coding == 0x5E);
  const uint8_t zero[2] = {0, 0}, ff[2] = {0xFF, 0xFF};
  CHECK(key_state(0x32, zero, 2) == KeyState::SET && key_state(0x33, zero, 2) == KeyState::UNSET);  // 0000 unset on 33-35 only
  CHECK(key_state(0x32, ff, 2) == KeyState::UNSET && key_state(0x31, zero, 0) == KeyState::UNKNOWN);
  CHECK(key_state(0x33, ff, 2) == KeyState::SET && key_state(0x35, ff, 2) == KeyState::SET);  // 65535 is a key value
}

// One remote stored per key, then Mode I to FFFF: the receiver merges them (spec 9.5).
static void remote_merge() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  auto rec = [](uint8_t key, uint8_t cmd, uint8_t counter) {
    proto::Remote m;
    m.serial = 0x3F40C6;
    m.key = key;
    m.cmd = cmd;
    m.counter = counter;
    return proto::make_record(m);
  };
  Got<Written> a, b, merged;
  rx.store(rec(1, 1, 1), 1, a.cb(), g.t);
  rx.store(rec(2, 3, 1), 3, b.cb(), g.t);
  rx.store(rec(0, 0, 2), FIRST_FREE, merged.cb(), g.t);
  CHECK(g.until(merged.done) && a.v.slot == 1 && b.v.slot == 3 && !merged.v.error && g.s.slots_used() == 2);
  Got<Slot> s1;
  rx.read_slot(1, s1.cb(), g.t);
  CHECK(g.until(s1.done) && s1.v.record == rec(0, 0, 2));  // the Mode I record took the remote's first slot (spec 9.5)
  Got<Slot> s3;
  rx.read_slot(3, s3.cb(), g.t);
  CHECK(g.until(s3.done) && s3.v.empty && s3.v.record == Bytes(8, 0));  // zeroed: empty, not serial 000000
}

static void receiver_faults() {
  {  // a slot out of range (-1 and 65535 would be FF FF, the first-free target): nothing read, nothing written
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    Got<Written> a, b;
    Got<Slot> c;
    rx.set_enabled(-1, -1, false, a.cb(), g.t);
    rx.set_enabled(65535, -1, false, b.cb(), g.t);
    rx.read_slot(SLOT_COUNT, c.cb(), g.t);
    CHECK(g.until(c.done) && a.v.error && b.v.error && c.v.error && !strcmp(c.v.error, "no such slot"));
    CHECK(!g.count(0x0A, 0x25, proto::OP_GET) && !g.count(0x0A, 0x25, proto::OP_SET));
  }
  {  // PIN stored, flag refused: a partial result, nothing rolled back (spec 6.5)
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    bool reject = true;
    g.on_tx = [&](const Bytes &f) {
      if (reject && is(f, 0x0A, 0x40, proto::OP_SET)) {
        g.inject.push_back(ack(f, 0xF2));
        return false;
      }
      return true;
    };
    Got<PinWritten> p;
    rx.set_pin(1234, true, p.cb(), g.t);
    CHECK(g.until(p.done) && p.v.pin_written && !p.v.flag_written && p.v.error && g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0x04, 0xD2}));
    CHECK(g.count(0x0A, 0x10, proto::OP_SET) == 1);
    reject = false;
    Got<PinWritten> p2;
    rx.set_pin(1234, true, p2.cb(), g.t);
    CHECK(g.until(p2.done) && p2.v.verified && p2.v.word == 0xFEFD);
  }
  {  // learn cancelled while waiting: never armed
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    Got<Slot> s;
    Got<LearnEnd> l;
    rx.read_slot(0, s.cb(), g.t);
    rx.cancel(rx.learn(60000, nullptr, l.cb(), g.t));
    CHECK(g.until(s.done) && l.done && l.v.error == transport::CANCELLED && !g.count(0x0A, 0x26, proto::OP_SET));
  }
  {  // a store cancelled while waiting: nothing written
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    Got<Slot> s;
    Got<Written> w;
    rx.read_slot(0, s.cb(), g.t);
    rx.cancel(rx.store(Bytes(8, 1), FIRST_FREE, w.cb(), g.t));
    CHECK(g.until(s.done) && w.v.error == transport::CANCELLED && !g.count(0x0A, 0x25, proto::OP_SET));
  }
  {  // cancelled after the arm went out, and the receiver refuses to stop: three tries, then said so
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
    OpId lid{};
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      if (is(f, 0x0A, 0x26, proto::OP_SET) && proto::data(v)[0] == 0) {
        g.inject.push_back(ack(f, 0xF2));
        return false;
      }
      if (is(f, 0x0A, 0x26, proto::OP_SET)) rx.cancel(lid);
      return true;
    };
    Got<LearnEnd> l;
    lid = rx.learn(60000, nullptr, l.cb(), g.t);
    CHECK(g.until(l.done) && !l.v.stopped && l.v.error && g.count(0x0A, 0x26, proto::OP_SET) == 4);
  }
  {  // a store waits for the learn session in front of it
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
    Got<LearnEnd> l;
    Got<Written> w;
    rx.learn(5000, nullptr, l.cb(), g.t);
    rx.store(Bytes(8, 1), FIRST_FREE, w.cb(), g.t);
    g.run(4000);
    CHECK(!w.done && !g.count(0x0A, 0x25, proto::OP_SET));
    CHECK(g.until(w.done) && l.done && l.v.stopped && w.v.acked);
  }
  {  // a receiver that stops answering ends a scan after 5 slots
    Rig g;
    OxiClient rx(g.bus, RX, ALL);
    g.on_tx = [](const Bytes &f) { return !is(f, 0x0A, 0x25, proto::OP_GET); };
    Got<SlotScan> scan;
    rx.read_slots(0, 100, nullptr, scan.cb(), g.t);
    CHECK(g.until(scan.done) && scan.v.stopped_at == 4 && scan.v.unread == 5 && g.count(0x0A, 0x25, proto::OP_GET) == 15);
  }
}

// Two edits of the configuration word asked back to back: the second starts from the word the first wrote.
static void overlapping_edits() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  Got<ConfigWritten> a, b;
  rx.set_config_bit(9, true, a.cb(), g.t);
  rx.set_config_bit(10, true, b.cb(), g.t);
  CHECK(g.until(b.done) && a.v.match && b.v.match && g.s.value(0x0A, 0x40) == (Bytes{0xF9, 0xFD}));
  Got<PinWritten> p;
  rx.set_pin(1234, true, p.cb(), g.t);
  CHECK(g.until(p.done) && p.v.verified && g.s.value(0x0A, 0x40) == (Bytes{0xF8, 0xFD}));
}

// ---------------- key tracker

static void keys() {
  auto key = [](bool mode2, uint8_t v) {
    proto::KeyEvent e;
    e.mode2 = mode2;
    e.value = v;
    e.released = !v;
    return e;
  };
  {  // a tap: press, its release at about 1.37 s, no hold
    KeyTracker k;
    KeyAction a = k.feed(key(false, 1), 0);
    CHECK(a.kind == KeyAction::PRESS && !a.mode2 && a.value == 1);
    CHECK(k.next_deadline(0) == 1600 && k.tick(1000).kind == KeyAction::NONE);
    CHECK(k.feed(key(false, 1), 1050).kind == KeyAction::NONE);  // the repeat about every 1.05 s (spec 3.6)
    a = k.feed(key(false, 0), 1370);
    CHECK(a.kind == KeyAction::RELEASE && a.duration == 1370 && k.tick(2000).kind == KeyAction::NONE);
  }
  {  // held: HOLD 1600 ms after the first frame, once, then the release
    KeyTracker k;
    k.feed(key(true, 3), 0);
    k.feed(key(true, 3), 1050);
    CHECK(k.tick(1599).kind == KeyAction::NONE);
    KeyAction a = k.tick(1600);
    CHECK(a.kind == KeyAction::HOLD && a.mode2 && a.value == 3 && k.tick(1700).kind == KeyAction::NONE);
    k.feed(key(true, 3), 2100);
    k.feed(key(true, 3), 3150);
    a = k.feed(key(true, 0), 3500);
    CHECK(a.kind == KeyAction::RELEASE && a.duration == 3500 && a.mode2);
  }
  {  // a lost release: a gap over 3 s is a new press; under it, the same one
    KeyTracker k;
    k.feed(key(false, 4), 0);
    CHECK(k.feed(key(false, 4), 2999).kind == KeyAction::NONE);
    KeyAction ended;
    CHECK(k.feed(key(false, 4), 6000, &ended).kind == KeyAction::PRESS);
    CHECK(ended.kind == KeyAction::RELEASE && ended.value == 4 && ended.duration == 6000);  // the first press's
    CHECK(k.feed(key(false, 0), 7000).kind == KeyAction::RELEASE && k.feed(key(false, 0), 7100).kind == KeyAction::NONE);
  }
  {  // another key (or mode) within 3 s of a lost release: the held one is released first, then the new press
    KeyTracker k;
    KeyAction ended;
    k.feed(key(false, 1), 0);
    KeyAction a = k.feed(key(false, 2), 1000, &ended);
    CHECK(a.kind == KeyAction::PRESS && a.value == 2 && !a.mode2);
    CHECK(ended.kind == KeyAction::RELEASE && ended.value == 1 && ended.duration == 1000);
    ended = KeyAction{};
    a = k.feed(key(true, 2), 1500, &ended);
    CHECK(a.kind == KeyAction::PRESS && a.mode2 && ended.kind == KeyAction::RELEASE && !ended.mode2);
    ended = KeyAction{};
    CHECK(k.feed(key(true, 2), 2500, &ended).kind == KeyAction::NONE && ended.kind == KeyAction::NONE);  // a repeat
    CHECK(k.feed(key(false, 0), 3000).kind == KeyAction::RELEASE && k.feed(key(false, 0), 3100).kind == KeyAction::NONE);
  }
  {  // the long form names the remote (spec 3.6): the same key of another remote is another press, its own repeat not
    auto id = [&](uint32_t code, uint16_t round) {
      proto::KeyEvent e = key(false, 1);
      e.has_id = true;
      e.code = code;
      e.round = round;
      return e;
    };
    KeyTracker k;
    KeyAction ended;
    CHECK(k.feed(id(0x11111111, 1), 0).kind == KeyAction::PRESS);
    CHECK(k.feed(id(0x11111111, 2), 1050).kind == KeyAction::NONE);
    CHECK(k.feed(id(0x22222222, 1), 1500, &ended).kind == KeyAction::PRESS && ended.kind == KeyAction::RELEASE);
    CHECK(k.feed(key(false, 1), 2000).kind == KeyAction::NONE);  // a short frame names no remote: the same press
    proto::KeyEvent rel = key(false, 0);
    rel.has_id = true;
    rel.code = 0x11111111;  // a release naming another remote ends nothing; one naming the held one does
    CHECK(k.feed(rel, 2100).kind == KeyAction::NONE);
    rel.code = 0x22222222;
    CHECK(k.feed(rel, 2200).kind == KeyAction::RELEASE);
  }
  {  // thresholds are parameters
    KeyTracker k(500, 1000);
    k.feed(key(false, 2), 0);
    CHECK(k.tick(500).kind == KeyAction::HOLD && k.feed(key(false, 2), 900).kind == KeyAction::NONE);
    CHECK(k.feed(key(false, 2), 2300).kind == KeyAction::PRESS);
  }
  {  // fed from the bus: the simulator's Mode I key frames, parsed with proto
    Rig g;
    KeyTracker k;
    std::vector<KeyAction> got;
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) {
      proto::KeyEvent e;
      if (d == '<' && proto::parse_key_event(View{f, n}, e)) got.push_back(k.feed(e, now));
    });
    g.s.press_key(4, g.t);
    g.run(1000);
    CHECK(got.size() == 2 && got[0].kind == KeyAction::PRESS && got[0].value == 4 && got[1].kind == KeyAction::RELEASE);
    // A Mode II key held 2.5 s: repeats every ~1.05 s are one press, then a hold, then one release.
    got.clear();
    size_t frames = 0;
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t) {
      proto::KeyEvent e;
      frames += d == '<' && proto::parse_key_event(View{f, n}, e);
    });
    g.ticks.push_back([&](uint32_t now) {
      if (KeyAction a = k.tick(now); a.kind != KeyAction::NONE) got.push_back(a);
    });
    g.s.press_key(3, g.t, true, 2500);
    g.run(3000);
    got.erase(std::remove_if(got.begin(), got.end(), [](const KeyAction &a) { return a.kind == KeyAction::NONE; }), got.end());
    CHECK(frames == 4 && got.size() == 3 && got[0].kind == KeyAction::PRESS && got[0].mode2 && got[0].value == 3);
    CHECK(got[1].kind == KeyAction::HOLD && got[2].kind == KeyAction::RELEASE && got[2].duration >= 2500 &&
          got[2].duration < 2600);
  }
}

// ---------------- control-unit emulator

static void emulator() {
  {  // a real control unit answers the receiver's search during the listen window: refused, never a frame
    Rig g(sim::swing(), CU);
    g.s.rx_search = true;
    Emulator em(g.bus);
    bool refused = false;
    em.on_refused = [&] { refused = true; };
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    em.set_state(5, g.t);
    g.run(60000);
    CHECK(refused && em.mode() == Emulator::Mode::REFUSED && g.s.rx_bound());
    CHECK(g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D"});  // the probe only
  }
  {  // alone with the receiver
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    g.s.rx_search = true;
    Emulator em(g.bus);
    std::vector<uint32_t> at;
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) {
      em.tap(d, f, n, now);
      if (d == '>') at.push_back(now);
    });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    const uint32_t t0 = g.t;
    CHECK(em.start(t0));
    g.run(11000);
    // the probe, then silence; the receiver's search at 10.5 s goes unanswered
    CHECK(g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D"} && !g.s.rx_bound() && em.mode() == Emulator::Mode::LISTENING);
    g.run(12000);
    CHECK(g.s.rx_bound() && g.sent.size() == 2 && at[1] - t0 >= 12000);  // the type reply only: no state set yet
    CHECK(link::hex(g.sent[1]) == "55 0E 00 0A 00 03 08 07 06 04 00 19 01 00 03 1F 0E");
    em.set_state(4, g.t);
    em.set_state(4, g.t);  // no change, nothing sent
    g.run(100);
    CHECK(g.sent.size() == 3 && g.s.rx_heard_state == 4);
    g.run(59000);
    CHECK(g.sent.size() == 3);
    g.run(1000);
    CHECK(g.sent.size() == 4 && link::hex(g.sent[3]) == "55 0E FF FF 00 03 01 07 05 04 02 04 00 00 00 02 0E");  // every 60 s
    // A control unit appears later: its first frame stops the emulator.
    g.inject.push_back(link::make_frame({0xFF, 0x01}, CU, link::DEP, {0x04, 0x02, 0x05, 0, 0, 0, 0, 0}));
    g.run(10);
    em.set_state(5, g.t);
    g.run(70000);
    CHECK(em.mode() == Emulator::Mode::REFUSED && g.sent.size() == 4);
  }
  {  // a control unit at another address answers the receiver's search, not our probe (spec 6.10): refused
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    em.set_receiver(RX);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(3000);
    g.inject.push_back(link::make_frame(RX, {0x00, 0x05}, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x03}));
    g.run(20000);
    CHECK(em.mode() == Emulator::Mode::REFUSED && g.sent.size() == 1);
  }
  for (const Bytes &ev : {Bytes{0x04, 0x02, 0x01, 0, 0, 0}, Bytes{0x04, 0x40, 0x02, 0x01, 0x20, 0}}) {
    // a control unit at another address that missed the probe: its state or movement event stops the emulator
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    bool refused = false;
    em.on_refused = [&] { refused = true; };
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(13000);
    CHECK(em.mode() == Emulator::Mode::RUNNING);
    g.inject.push_back(link::make_frame(link::BROADCAST, {0x00, 0x07}, link::DEP, ev));
    g.run(10);
    CHECK(refused && em.mode() == Emulator::Mode::REFUSED);
  }
  // Its policy: exactly the three frame shapes.
  CHECK(!Emulator::Frames(0x03).check(link::make_frame(link::BROADCAST, link::ME, link::DMP, proto::dmp_get(4, 0)).data(), 16));
  CHECK(Emulator::Frames(0x03).check(link::make_frame(link::BROADCAST, CU, link::DMP, proto::dmp_get(4, 0)).data(), 16));
  CHECK(Emulator::Frames(0x03).check(link::make_frame(RX, CU, link::DMP, proto::dmp_get(4, 0)).data(), 16));
  Emulator::Frames p(0x03);
  auto ok = [&](const Bytes &f) { return !p.check(f.data(), f.size()); };
  CHECK(ok(link::make_frame(RX, CU, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x03})));
  CHECK(ok(link::make_frame(link::BROADCAST, CU, link::DEP, {0x04, 0x02, 0x05, 0, 0, 0})));
  CHECK(!ok(link::make_frame(RX, CU, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x01})));
  CHECK(!ok(link::make_frame(CU, CU, link::DEP, {0x04, 0x02, 0x05, 0, 0, 0})) && !ok(link::make_frame(RX, CU, link::DMP, proto::dmp_set(0x0A, 0x25, Bytes(10, 0)))));
}

// ---------------- write targets, confirmation, cancellation, lifetime

// Operations and bus tickets are different things.
static_assert(!std::is_convertible_v<transport::Ticket, OpId> && !std::is_convertible_v<OpId, transport::Ticket>);

// A parameter is written only to the node it was read from, never to a broadcast or wildcard address.
static void write_target() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Node n = walked(g, cu);
  const Param p = *find(n, 4, 0x81);
  CHECK(p.node == CU);
  g.sent.clear();
  Got<WriteResult> a, b, c;
  cu.write_param(RX, p, -1, 30, true, a.cb(), g.t);
  cu.write_param(link::BROADCAST, p, -1, 30, true, b.cb(), g.t);
  cu.write_param({0x00, 0x7F}, p, -1, 30, true, c.cb(), g.t);
  CHECK(g.until(c.done) && a.v.error == WRONG_NODE && b.v.error == WRONG_NODE && c.v.error == WRONG_NODE && g.sent.empty());
}

// Clearing p.confirm does not remove the need to confirm: DANGER, execute or clear type, or one of the unit's actions.
static void confirm_recomputed() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Node n = walked(g, cu);
  Param danger = *find(n, 4, 0x81), trigger = danger, action = danger;
  danger.reg = 0x0F;  // go to position: DANGER (spec 5.2)
  trigger.desc.type = 0x80;  // execute (spec 4.5)
  action.reg = 0x0B;  // search positions: an action by its register (spec 9.1), whatever the Param says
  action.menu_action = false;
  for (Param *p : {&danger, &trigger, &action}) p->confirm = false;
  g.sent.clear();
  Got<WriteResult> a, b, c;
  cu.write_param(CU, danger, -1, 30, false, a.cb(), g.t);
  cu.write_param(CU, trigger, -1, 30, false, b.cb(), g.t);
  cu.write_param(CU, action, -1, 30, false, c.cb(), g.t);
  CHECK(g.until(c.done) && a.v.error == NEEDS_CONFIRM && b.v.error == NEEDS_CONFIRM && c.v.error == NEEDS_CONFIRM && g.sent.empty());
}

static void pin_needs_confirm() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  Got<PinWritten> a, b;
  rx.set_pin(1234, false, a.cb(), g.t);
  rx.set_pin(0, false, b.cb(), g.t);
  CHECK(g.until(b.done) && a.v.error == NEEDS_CONFIRM && b.v.error == NEEDS_CONFIRM && !a.v.pin_written && g.sent.empty());
}

// A write whose frame has not been handed out yet is withdrawn by cancel: nothing goes out.
static void cancel_unsent_write() {
  Rig g;
  CuClient cu(g.bus, ALL);
  OxiClient rx(g.bus, RX, ALL);
  g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
  Node n = walked(g, cu);
  g.run(100);
  g.sent.clear();
  Got<WriteResult> w;
  cu.cancel(cu.write_param(CU, *find(n, 4, 0x81), -1, 30, false, w.cb(), g.t));
  CHECK(w.done && w.v.error == transport::CANCELLED && !w.v.acked);
  Got<Written> s;
  rx.cancel(rx.store(Bytes(8, 1), FIRST_FREE, s.cb(), g.t));
  CHECK(s.done && s.v.error == transport::CANCELLED && !s.v.acked);
  Got<LearnEnd> l;
  rx.cancel(rx.learn(60000, nullptr, l.cb(), g.t));
  CHECK(l.done && l.v.error == transport::CANCELLED && !l.v.stopped);
  g.run(2000);
  CHECK(g.sent.empty() && g.s.slots_used() == 1 && !g.s.learning());
}

// A write handed out (poll_tx) but not yet reported sent: cancelling cannot stop it, the outcome is unknown.
static void cancel_handed_out_write() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  g.run(50);
  Got<Written> s;
  const OpId id = rx.store({0x56, 0x34, 0x12, 0x00, 0x07, 0x00, 0x00, 0x00}, 3, s.cb(), g.t);
  Bytes f;
  CHECK(g.bus.poll_tx(++g.t, f));
  rx.cancel(id);
  g.bus.sent(g.t);
  CHECK(s.done && s.v.error == transport::NO_ACK && !s.v.acked);
}

// The read's reply and an unrelated frame in one feed; the tap cancels on the second: no SET built on that read.
static void cancel_between_read_and_write() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  Bytes held;
  g.on_rx = [&](const Bytes &f) {
    if (held.empty() && is(f, 0x0A, 0x40, 0x19)) {
      held = f;
      return false;
    }
    return true;
  };
  OpId id{};
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t) {
    proto::StateEvent e;
    if (d == '<' && proto::parse_state_event(View{f, n}, e)) rx.cancel(id);
  });
  Got<ConfigWritten> c;
  id = rx.set_config_bit(9, true, c.cb(), g.t);
  for (int i = 0; i < 500 && held.empty(); i++) g.step();
  CHECK(!held.empty());
  Bytes batch{0};
  batch.insert(batch.end(), held.begin(), held.end());
  const Bytes ev = link::make_frame({0xFF, 0x01}, CU, link::DEP, {0x04, 0x02, 0x05, 0, 0, 0});
  batch.push_back(0);
  batch.insert(batch.end(), ev.begin(), ev.end());
  g.bus.feed(batch.data(), batch.size(), ++g.t);
  g.run(1000);
  CHECK(c.done && c.v.error == transport::CANCELLED && !g.count(0x0A, 0x40, proto::OP_SET) && g.s.value(0x0A, 0x40) == (Bytes{0xFF, 0xFD}));
}

// The configuration word is exactly 2 bytes (spec 6.6): a longer one is no state and no base for a write. A read-back
// that differs is returned as read.
static void config_word_shape() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  int replace = 0;  // replies of 0A/40 still to replace
  Bytes with;
  g.on_rx = [&](const Bytes &f) {
    if (replace && is(f, 0x0A, 0x40, 0x19)) {
      replace--;
      Bytes m{0x0A, 0x40, 0x19, uint8_t(with.size()), 0x00};
      m.insert(m.end(), with.begin(), with.end());
      g.inject.push_back(link::make_frame(link::ME, RX, link::DMP, m));
      return false;
    }
    return true;
  };
  replace = 2;
  with = {0xFF, 0xFD, 0x00};
  Got<Config> c;
  Got<ConfigWritten> w;
  rx.read_config(c.cb(), g.t, ConfigRead::WORD);
  rx.set_config_bit(9, true, w.cb(), g.t);
  CHECK(g.until(w.done) && c.v.error && w.v.error && w.v.observed < 0 && !g.count(0x0A, 0x40, proto::OP_SET));
  // The write goes through; the read-back shows another word: reported as read, not as written.
  g.on_tx = [&](const Bytes &f) {
    if (is(f, 0x0A, 0x40, proto::OP_SET)) replace = 1;
    return true;
  };
  with = {0xFF, 0xFF};
  Got<ConfigWritten> m;
  rx.set_config_bit(9, true, m.cb(), g.t);
  CHECK(g.until(m.done) && m.v.error && !m.v.match && m.v.word == 0xFDFD && m.v.observed == 0xFFFF);
}

// Reads go through the owner's read policy, checked when the frame is handed out: shut in the same step, nothing leaves.
static void read_policy_barrier() {
  struct Shut : transport::Policy {
    bool shut = false;
    const char *check(const uint8_t *f, size_t n) const override { return shut ? "shut" : read_only().check(f, n); }
  } reads;
  Rig g;
  OxiClient rx(g.bus, RX, ALL, reads);
  Got<Config> c;
  rx.read_config(c.cb(), g.t, ConfigRead::WORD);
  reads.shut = true;
  g.run(2000);
  CHECK(c.done && c.v.error && g.sent.empty());
  reads.shut = false;
  Got<Config> c2;
  rx.read_config(c2.cb(), g.t, ConfigRead::WORD);
  CHECK(g.until(c2.done) && !c2.v.error && c2.v.word == 0xFFFD);
}

// The session ends while its re-arm still waits for the line: the arm is withdrawn, the stop goes out.
static void learn_end_withdraws_arm() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
  Got<LearnEnd> l;
  const uint32_t t0 = g.t;
  rx.learn(10050, nullptr, l.cb(), t0);
  while (g.t < t0 + 9990) g.step();
  // Another user holds the bus over the re-arm time: a 700 ms collecting exchange.
  const Bytes get = link::make_frame(CU, link::ME, link::DMP, proto::dmp_get(4, 1));
  g.bus.submit(transport::Request::exchange(get, transport::Match{}, 700, 0, true), read_only(), nullptr, g.t);
  CHECK(g.until(l.done) && l.v.stopped && !l.v.error);
  int arms = 0, stops = 0;
  for (auto &f : g.sent)
    if (is(f, 0x0A, 0x26, proto::OP_SET)) (proto::data(View{f.data(), f.size()})[0] ? arms : stops)++;
  CHECK(arms == 1 && stops == 1);
}

// A client or emulator destroyed with requests on the bus: the bus keeps running with nothing pointing into them.
static void destroy_with_requests() {
  {
    Rig g;
    auto cu = std::make_unique<CuClient>(g.bus, ALL);
    bool called = false;
    cu->identity(CU, [&](const Identity &) { called = true; }, g.t);
    g.run(30);
    cu.reset();
    g.run(3000);
    CHECK(!called);
  }
  {  // destroyed between handing out a write and its acknowledgement
    Rig g;
    auto rx = std::make_unique<OxiClient>(g.bus, RX, ALL);
    bool called = false;
    rx->store({0x56, 0x34, 0x12, 0x00, 0x07, 0x00, 0x00, 0x00}, 3, [&](const Written &) { called = true; }, g.t);
    Bytes f;
    CHECK(g.bus.poll_tx(++g.t, f));
    rx.reset();
    g.bus.sent(g.t);
    g.run(2000);
    CHECK(!called);
  }
  {
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    auto em = std::make_unique<Emulator>(g.bus);
    CHECK(em->start(g.t));
    em.reset();
    g.run(1000);
    CHECK(g.sent.empty());
  }
}

// set_enabled and erase need an 8- or 10-byte record (spec 6.3).
static void record_layout() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  // the slot read answered with a 9-byte record
  g.on_rx = [&](const Bytes &f) {
    if (!is(f, 0x0A, 0x25, 0x01)) return true;
    View v{f.data(), f.size()};
    Bytes m(v.msg(), v.msg() + v.msg_len());
    m.push_back(0x00);
    m[3] = uint8_t(m.size() - 5);
    g.inject.push_back(link::make_frame(v.to(), v.from(), link::DMP, m));
    return false;
  };
  Got<Written> en, er;
  rx.set_enabled(0, -1, false, en.cb(), g.t);
  rx.erase(0, -1, er.cb(), g.t);
  CHECK(g.until(er.done) && en.v.error && er.v.error && !g.count(0x0A, 0x25, proto::OP_SET));
}

// A read-back or a position of another size than the descriptor's is not a value; a lost read-back reply is retried.
static void value_sizes() {
  Rig g;
  CuClient cu(g.bus, ALL);
  Node n = walked(g, cu);
  int dropped = 0;
  auto resize = [&](uint8_t reg, size_t extra, bool drop_first) {
    g.on_rx = [&g, &dropped, reg, extra, drop_first](const Bytes &f) {
      if (!is(f, 4, reg, 0x19)) return true;
      if (drop_first && !dropped) {
        dropped = 1;
        return false;
      }
      View v{f.data(), f.size()};
      Bytes m(v.msg(), v.msg() + v.msg_len());
      m.insert(m.end(), extra, 0x00);
      m[3] = uint8_t(m.size() - 5);
      g.inject.push_back(link::make_frame(v.to(), v.from(), link::DMP, m));
      return false;
    };
  };
  resize(0x81, 0, true);  // first read-back reply lost: the retry reads it
  const int gets = g.count(4, 0x81, proto::OP_GET);
  Got<WriteResult> ok;
  cu.write_param(CU, *find(n, 4, 0x81), -1, 31, false, ok.cb(), g.t);
  CHECK(g.until(ok.done) && ok.v.read_back && ok.v.value_after == Bytes{31} && dropped == 1 && g.count(4, 0x81, proto::OP_GET) == gets + 2);
  resize(0x81, 1, false);  // a 2-byte value for a 1-byte register
  Got<WriteResult> w;
  cu.write_param(CU, *find(n, 4, 0x81), -1, 32, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.acked && !w.v.read_back && w.v.value_after.empty());
  resize(0x11, 1, false);  // 3 bytes for a 2-byte position
  Got<Positions> ps;
  cu.positions(CU, ps.cb(), g.t);
  CHECK(g.until(ps.done) && !ps.v.error && ps.v.values.size() == 2 && ps.v.values[0].error && ps.v.values[1].error);
}

// Commands fail closed: nothing but the exact Stop until the 04/08 list was read; one device only (spec 2.3, 3.2).
// A reply to INFO 04/08 that is a well-formed descriptor but not the command list's shape (spec 4.5): no list.
static void command_list_shape() {
  for (const Bytes &info : {Bytes{0x01, 0x00, 0xF3, 0x61, 0x02, 0x03, 0x04},     // unit F3, not F2
                            Bytes{0x01, 0x00, 0xF2, 0x41, 0x02, 0x03, 0x04},     // by index
                            Bytes{0x02, 0x00, 0xF2, 0x61, 0x01, 0x00, 0x03},     // 2-byte items
                            Bytes{0x01, 0x81, 0xF2, 0x61, 0x02, 0x03, 0x04}}) {  // diagnostic type
    Rig g;
    CuClient cu(g.bus, ALL);
    g.on_tx = [&](const Bytes &f) {
      if (!is_info(f, 4, 0x08)) return true;
      Bytes m{0x04, 0x08, 0x09, uint8_t(info.size()), 0x00};
      m.insert(m.end(), info.begin(), info.end());
      g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, m));
      return false;
    };
    const char *err = nullptr;
    bool done = false;
    cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
    CHECK(g.until(done) && err && !cu.command(CU, 0x03, nullptr, g.t));
    Got<Identity> id;
    cu.identity(CU, id.cb(), g.t);
    CHECK(g.until(id.done) && id.v.commands.empty() && !cu.command(CU, 0x03, nullptr, g.t));
  }
}

// read_param: a type-25 descriptor with its 04/10 ratio, read once per node until forgotten (spec 4.5); only the values
// asked for (spec 4.4); no GET behind an INFO without an answer; the transport's error, not a status, when a read got
// none.
static void param_reads() {
  {
    Rig g(sim::sliding());
    CuClient cu(g.bus, ALL);
    Got<Param> a, b;
    cu.read_param(CU, 4, 0x24, a.cb(), g.t);
    CHECK(g.until(a.done) && !a.v.error && a.v.desc.scale == 100 && (a.v.desc.flags & 0x10) && a.v.desc.unit == 0x14);
    CHECK(proto::format_value(a.v.desc, a.v.values[0].data(), 2) == "0.5 m" && g.count(4, 0x10, proto::OP_GET) == 1);
    cu.read_param(CU, 4, 0x21, b.cb(), g.t);
    CHECK(g.until(b.done) && b.v.desc.scale == 100 && g.count(4, 0x10, proto::OP_GET) == 1);  // once per node
    cu.forget(CU);
    Got<Param> c;
    cu.read_param(CU, 4, 0x21, c.cb(), g.t);
    CHECK(g.until(c.done) && c.v.desc.scale == 100 && g.count(4, 0x10, proto::OP_GET) == 2);
  }
  Rig g;
  CuClient cu(g.bus, ALL);
  Got<Param> one, none;
  cu.read_param(CU, 4, 0x1B, one.cb(), g.t, [](const Param &, int i) { return i == 1; });
  CHECK(g.until(one.done) && one.v.values.size() == 2 && one.v.values[0].empty() && one.v.values[1] == g.s.value(4, 0x1B, 1));
  CHECK(g.sent.size() == 2);  // INFO, index 1
  cu.read_param(CU, 4, 0x81, none.cb(), g.t, [](const Param &, int) { return false; });
  CHECK(g.until(none.done) && none.v.desc.ok && none.v.values.empty() && g.sent.size() == 3);
  g.on_tx = [](const Bytes &f) { return !is_info(f, 4, 0x81); };
  Got<Param> lost;
  cu.read_param(CU, 4, 0x81, lost.cb(), g.t);
  CHECK(g.until(lost.done) && lost.v.error == transport::NO_REPLY && !g.count(4, 0x81, proto::OP_GET));
  g.on_tx = [&](const Bytes &f) {
    if (!is(f, 4, 0x81, proto::OP_GET)) return true;
    cu.stop(CU, nullptr, g.t);  // a Stop while the GET waits for its reply
    return false;
  };
  Got<Param> stopped;
  cu.read_param(CU, 4, 0x81, stopped.cb(), g.t);
  CHECK(g.until(stopped.done) && stopped.v.error == transport::INTERRUPTED && stopped.v.status == 0xFF);
  // A SET the policy does not list never leaves: not sent, nothing to read back.
  g.on_tx = nullptr;
  const AllowList few({}, {{4, 0x81}});
  CuClient narrow(g.bus, few);
  Got<Param> b2;
  narrow.read_param(CU, 4, 0xB2, b2.cb(), g.t);
  CHECK(g.until(b2.done) && b2.v.writable);
  Got<WriteResult> w;
  narrow.write_param(CU, b2.v, -1, 1, false, w.cb(), g.t);
  CHECK(g.until(w.done) && w.v.error && !w.v.sent && !w.v.read_back && !g.count(4, 0xB2, proto::OP_SET));
}

// A descriptor with 255 indexes (the count is one byte from the device, spec 4.4): steps that end at once must not
// nest, or a small task stack overflows. The frame address of the want callback stays put across every index.
static void many_indexes() {
  sim::Fixture fx = sim::swing();
  for (auto &r : fx.regs)
    if (r.dev == 4 && r.reg == 0x24) r.info[4] = 0xFF;
  Rig g(fx);
  CuClient cu(g.bus, ALL);
  uintptr_t lo = UINTPTR_MAX, hi = 0;
  int asked = 0;
  Got<Param> p;
  cu.read_param(CU, 4, 0x24, p.cb(), g.t, [&](const Param &, int i) {
    const uintptr_t a = uintptr_t(__builtin_frame_address(0));
    lo = std::min(lo, a);
    hi = std::max(hi, a);
    asked++;
    return i == 0;
  });
  CHECK(g.until(p.done) && !p.v.error && p.v.desc.idx_count == 255 && p.v.values.size() == 255 && asked == 255);
  CHECK(hi - lo < 4096);
  CHECK(g.count(4, 0x24, proto::OP_GET) == 1);
}

// A menu of 120 headings (paged with a 1-byte offset, spec 4.2, 4.6): the walk's entries end at once and must not nest a level each. Its
// done callback runs as deep as a plain read's.
static void long_menu() {
  sim::Fixture fx = sim::swing();
  fx.menu.clear();
  for (int i = 0; i < 120; i++) fx.menu.insert(fx.menu.end(), {0x08, 0xF0});
  Rig g(fx);
  CuClient cu(g.bus, ALL);
  uintptr_t at_walk = 0, at_read = 0;
  Got<Status> st;
  cu.status(CU, [&](const Status &s) { at_read = uintptr_t(__builtin_frame_address(0)); st.cb()(s); }, g.t);
  CHECK(g.until(st.done));
  bool done = false;
  cu.walk(CU, [&](const Node &n) {
    at_walk = uintptr_t(__builtin_frame_address(0));
    done = n.complete;
  }, g.t);
  CHECK(g.until(done, 600000));
  CHECK((at_walk > at_read ? at_walk - at_read : at_read - at_walk) < 4096);
}

// A refused receiver write is read back, a refusal being no proof nothing changed (spec 4.3).
static void refused_receiver_writes() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  const Bytes before(g.s.slot(0), g.s.slot(0) + 8);
  g.s.rx_refuse_sets = true;
  Got<Written> er, en, st;
  rx.erase(0, 0x000101, er.cb(), g.t);
  rx.set_enabled(0, 0x000101, false, en.cb(), g.t);
  rx.store(Bytes(8, 1), 5, st.cb(), g.t);
  CHECK(g.until(st.done) && er.v.error == REFUSED && er.v.read_back && er.v.after == before);
  CHECK(en.v.error == REFUSED && en.v.read_back && en.v.after == before && st.v.error == REFUSED && st.v.slot < 0);
  CHECK(g.count(0x0A, 0x25, proto::OP_GET) == 5);  // erase, enable: their read and the read-back; store: the read-back
  Got<PinWritten> p;
  rx.set_pin(1234, true, p.cb(), g.t);
  CHECK(g.until(p.done) && p.v.error == REFUSED && !p.v.pin_written && g.count(0x0A, 0x10, proto::OP_GET) == 1);
  // refused, and taken all the same: the read-back shows it
  g.s.rx_refuse_sets = false;
  g.s.refuse_config_sets = g.s.apply_refused_config_sets = true;
  Got<ConfigWritten> b;
  rx.set_config_bit(9, true, b.cb(), g.t);
  CHECK(g.until(b.done) && b.v.error == REFUSED && b.v.match && b.v.observed == b.v.word);
}

// 0A/20 (spec 6.12): only 01, 02, FF are sent; the erase runs in the background, so slot 0 is read after the wait until
// it reads empty, whatever the reply said.
static void erase_memory() {
  const AllowList erase({}, {{0x0A, 0x20}});
  {
    Rig g;
    OxiClient rx(g.bus, RX, erase);
    g.ticks.push_back([&rx](uint32_t t) { rx.tick(t); });
    for (uint8_t v : {0x00, 0x03, 0x80, 0xFE}) {
      Got<Erased> e;
      rx.erase_memory(v, nullptr, e.cb(), g.t);
      CHECK(g.until(e.done) && e.v.error == BAD_ERASE && !e.v.sent);
    }
    g.run(100);
    CHECK(g.sent.empty() && g.s.delete_hits == 0);  // a refused value sends no frame
    CHECK(!proto::slot_empty(g.s.slot(0), 8));
    Got<Erased> e;
    int seen = 0;
    rx.erase_memory(0x01, [&seen](const Erased &) { seen++; }, e.cb(), g.t);
    CHECK(g.until(e.done, 60000) && !e.v.error && e.v.sent && e.v.acked && e.v.empty && e.v.checks >= 1 && seen >= 2);
    CHECK(g.hex_sent()[0] == "55 0E 00 0A 50 90 08 07 C5 0A 20 A9 00 01 01 83 0E");
    // the first read of slot 0 only after the wait spec 6.12 gives
    bool after_wait = true;
    for (size_t i = 1; i < g.sent.size(); i++) {
      View v{g.sent[i].data(), g.sent[i].size()};
      after_wait &= proto::reg(v) == 0x25;
    }
    CHECK(after_wait && g.count(0x0A, 0x25, proto::OP_GET) == e.v.checks && g.s.slots_used() == 0);
  }
  {
    // acknowledged, nothing erased: slot 0 still holds its record when the checks end
    Rig g;
    OxiClient rx(g.bus, RX, erase);
    g.ticks.push_back([&rx](uint32_t t) { rx.tick(t); });
    g.s.rx_ack_unapplied = true;
    Got<Erased> e;
    rx.erase_memory(0xFF, nullptr, e.cb(), g.t);
    CHECK(g.until(e.done, 60000) && e.v.error == NOT_ERASED && e.v.sent && !e.v.empty && e.v.checks > 10);
  }
  {
    // refused: slot 0 is read all the same, the reply proves nothing (spec 6.12)
    Rig g;
    OxiClient rx(g.bus, RX, erase);
    g.ticks.push_back([&rx](uint32_t t) { rx.tick(t); });
    g.s.rx_refuse_sets = true;
    Got<Erased> e;
    rx.erase_memory(0x02, nullptr, e.cb(), g.t);
    CHECK(g.until(e.done, 60000) && e.v.error == NOT_ERASED && e.v.acked && e.v.status == 0xF2 && e.v.checks > 0);
    g.s.rx_refuse_sets = false;
    // cancelled during the wait: no slot read, the SET is not undone
    Got<Erased> c;
    const auto id = rx.erase_memory(0x01, nullptr, c.cb(), g.t);
    g.run(500);
    rx.cancel(id);
    const int gets = g.count(0x0A, 0x25, proto::OP_GET);
    CHECK(g.until(c.done) && c.v.error == transport::CANCELLED && c.v.sent && g.count(0x0A, 0x25, proto::OP_GET) == gets);
  }
}

static void commands_fail_closed() {
  Rig g;
  g.s.refuse_commands = 1;
  CuClient cu(g.bus, ALL);
  Got<Result> early;
  CHECK(!cu.command(CU, 0x03, [&](const Result &r) { early.done = true; early.v = r; }, g.t));
  CHECK(early.done && early.v.error == NO_LIST);
  CHECK(cu.stop(CU, nullptr, g.t));
  g.run(100);
  CHECK(g.sent.size() == 1 && proto::is_stop(g.sent[0].data(), g.sent[0].size()));
  const char *err = "";
  bool done = false;
  cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
  CHECK(g.until(done) && err == REFUSED);
  CHECK(!cu.command(CU, 0x03, nullptr, g.t));  // a refused list is no list
  done = false;
  cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
  CHECK(g.until(done) && !err && cu.command(CU, 0x03, nullptr, g.t));
  // A later refresh that fails takes the list away: refused, or no reply
  g.s.refuse_commands = 1;
  done = false;
  cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
  CHECK(g.until(done) && err == REFUSED && !cu.command(CU, 0x03, nullptr, g.t));
  done = false;
  cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
  CHECK(g.until(done) && !err && cu.command(CU, 0x03, nullptr, g.t));
  g.s.cu_present = false;
  done = false;
  cu.commands(CU, [&](const char *e) { err = e; done = true; }, g.t);
  CHECK(g.until(done) && err == transport::NO_REPLY && !cu.command(CU, 0x03, nullptr, g.t));
  g.s.cu_present = true;
  for (link::Addr a : {link::Addr{0xFF, 0xFF}, link::Addr{0x00, 0x7F}, link::Addr{0x00, 0xFF}}) {
    Got<Result> c, s;
    CHECK(!cu.command(a, 0x03, [&](const Result &r) { c.done = true; c.v = r; }, g.t) && c.v.error == NOT_UNICAST);
    CHECK(!cu.stop(a, [&](const Result &r) { s.done = true; s.v = r; }, g.t) && s.v.error == NOT_UNICAST);
  }
  // Discovery leaves out a wildcard source and keeps the order of the answers.
  g.s.crowded = true;
  Got<Discovery> d;
  cu.discover(d.cb(), g.t);
  CHECK(g.until(d.done) && d.v.nodes.size() == 3 && d.v.nodes[0].addr == RX && d.v.nodes[1].addr == CU &&
        d.v.nodes[2].addr == (link::Addr{0x00, 0x05}) && d.v.nodes[2].type == 4);
}

// 04/11 per index: a refused index keeps its place; no reply ends the read with NO_REPLY (spec 4.4).
static void position_holes() {
  Rig g;
  CuClient cu(g.bus, ALL);
  auto idx0 = [](const Bytes &f) {
    View v{f.data(), f.size()};
    return proto::is_dmp(v) && proto::dev(v) == 4 && proto::reg(v) == 0x11 && proto::op(v) == proto::OP_GET && proto::data(v)[0] == 0;
  };
  g.on_tx = [&](const Bytes &f) {
    if (!idx0(f)) return true;
    g.inject.push_back(link::make_frame(link::ME, CU, link::DMP, {0x04, 0x11, 0x19, 0x00, 0xF1}));
    return false;
  };
  std::vector<size_t> seen;
  Got<Positions> ps;
  cu.positions(CU, ps.cb(), g.t, [&](const proto::Desc &, size_t i, const Position &) { seen.push_back(i); });
  CHECK(g.until(ps.done) && !ps.v.error && ps.v.values.size() == 2 && seen == (std::vector<size_t>{0, 1}));
  CHECK(ps.v.values[0].error == REFUSED && !ps.v.values[1].error && ps.v.values[1].raw == 0);
  g.on_tx = [&](const Bytes &f) { return !idx0(f); };  // index 0 unanswered
  const size_t before = g.sent.size();
  Got<Positions> gone;
  cu.positions(CU, gone.cb(), g.t);
  CHECK(g.until(gone.done) && gone.v.error == transport::NO_REPLY && gone.v.values[1].error == transport::NO_REPLY);
  CHECK(g.sent.size() - before == 3);  // index 0 three times, index 1 never
}

// The emulator needs the control unit's address, and records its own frames when they leave.
static void emulator_guards() {
  {
    Rig g;  // default address
    Emulator em(g.bus);
    CHECK(!em.start(g.t) && em.mode() == Emulator::Mode::IDLE);
    g.run(20000);
    CHECK(g.sent.empty());
  }
  {  // a frame identical to ours, from someone else, before ours went out: refused, ours never sent
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(13000);
    CHECK(em.mode() == Emulator::Mode::RUNNING);
    const size_t before = g.sent.size();
    em.set_state(4, g.t);
    g.inject.push_back(link::make_frame(link::BROADCAST, CU, link::DEP, {0x04, 0x02, 0x04, 0, 0, 0}));
    g.run(100);
    CHECK(em.mode() == Emulator::Mode::REFUSED && g.sent.size() == before);
  }
  {  // an idle control unit (no events, no receiver search) answers the probe: refused
    Rig g(sim::swing(), CU);
    Emulator em(g.bus);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(20000);
    CHECK(em.mode() == Emulator::Mode::REFUSED && g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D"});
  }
  {  // a control unit at 00 05 answers the probe: refused all the same (00 03 is only the default, spec 2.3)
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    g.on_tx = [&](const Bytes &f) {
      if (is(f, 0x04, 0x00, proto::OP_GET))
        g.inject.push_back(link::make_frame(link::ME, {0x00, 0x05}, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x03}));
      return true;
    };
    CHECK(em.start(g.t));
    g.run(20000);
    CHECK(em.mode() == Emulator::Mode::REFUSED && g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D"});
  }
  {  // the receiver answers the probe itself (spec 4.5): not a control unit, the emulator starts after the window
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    em.set_receiver({0x00, 0x0A});
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    g.on_tx = [&](const Bytes &f) {
      if (is(f, 0x04, 0x00, proto::OP_GET))
        g.inject.push_back(link::make_frame(link::ME, {0x00, 0x0A}, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x0A}));
      return true;
    };
    CHECK(em.start(g.t));
    g.run(13000);
    CHECK(em.mode() == Emulator::Mode::RUNNING);
  }
  {  // no control unit: the probe goes unanswered, its own echo changes nothing, and the emulator starts after the window
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(11000);
    CHECK(em.mode() == Emulator::Mode::LISTENING && g.sent.size() == 1);
    g.run(2000);
    CHECK(em.mode() == Emulator::Mode::RUNNING && g.sent.size() == 1);
  }
  {  // a busy line past the window: the probe never leaves, is tried again, and RUNNING waits for it plus a reply time
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    Emulator em(g.bus);
    bool busy = true;
    const uint8_t noise = 0xFF;
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) {
      if (busy) g.bus.feed(&noise, 1, now);
      em.tick(now);
    });
    CHECK(em.start(g.t));
    g.run(14000);
    CHECK(em.mode() == Emulator::Mode::LISTENING && g.sent.empty() && g.bus.counters().busy > 100);
    busy = false;
    g.run(20);
    CHECK(g.hex_sent() == std::vector<std::string>{"55 0D FF FF 50 90 08 06 CE 04 00 99 00 00 9D 0D"});
    g.run(transport::REPLY_MS - 30);
    CHECK(em.mode() == Emulator::Mode::LISTENING);
    g.run(20);
    CHECK(em.mode() == Emulator::Mode::RUNNING && g.sent.size() == 1);
  }
  {  // separate lines (no echo): a frame identical to ours, after ours went out, is someone else's: refused
    Rig g(sim::swing(), CU);
    g.s.cu_present = false;
    g.echo = false;
    Emulator em(g.bus, 0x03, 12000, false);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { em.tap(d, f, n, now); });
    g.ticks.push_back([&](uint32_t now) { em.tick(now); });
    CHECK(em.start(g.t));
    g.run(13000);
    CHECK(em.mode() == Emulator::Mode::RUNNING);
    em.set_state(4, g.t);
    g.run(50);
    CHECK(g.sent.size() == 2 && em.mode() == Emulator::Mode::RUNNING);
    g.inject.push_back(g.sent.back());
    g.run(10);
    CHECK(em.mode() == Emulator::Mode::REFUSED);
  }
}

// Learn reports count only inside the session's window: after an acknowledged arm, before its time is up or its end
// begins; a late report never picks a remote (spec 6.4).
static void learn_window() {
  Rig g;
  g.s.learn_serial = 0;  // nobody presses: reports are fed by hand
  OxiClient rx(g.bus, RX, ALL);
  g.ticks.push_back([&](uint32_t now) { rx.tick(now); });
  const Bytes rep = link::make_frame(link::ME, RX, link::DMP,
                                     {0x0A, 0x26, 0x41, 0x08, 0x00, 0x20, 0x12, 0x34, 0x56, 0x01, 0x4B, 0x00, 0x00});
  std::vector<proto::LearnReport> got;
  auto feed = [&](uint32_t at) { rx.tap('<', rep.data(), rep.size(), at); };
  Got<LearnEnd> l;
  const OpId id = rx.learn(5000, [&](const proto::LearnReport &r) { got.push_back(r); }, l.cb(), g.t);
  feed(g.t);  // the arm not acknowledged yet
  CHECK(got.empty());
  g.run(300);
  feed(g.t);
  CHECK(got.size() == 1 && got[0].serial == 0x123456 && got[0].key == 2);
  feed(g.t + 6000);  // past the deadline, before the tick that ends the session
  CHECK(got.size() == 1);
  rx.cancel(id);  // the end has begun: learn mode off on the next tick
  feed(g.t);
  g.run(5);
  feed(g.t);
  CHECK(got.size() == 1);
  CHECK(g.until(l.done) && l.v.stopped);
  feed(g.t);
  CHECK(got.size() == 1);
  // A session that ran to its time: a report while learn mode off is going out is ignored too
  Got<LearnEnd> l2;
  rx.learn(1000, [&](const proto::LearnReport &r) { got.push_back(r); }, l2.cb(), g.t);
  g.run(1005);
  feed(g.t);
  CHECK(g.until(l2.done) && got.size() == 1);
  // A re-arm refused in the middle of the window: the end begins at once, reports while learn mode off is retried
  // are ignored though the time is not up
  Got<LearnEnd> l3;
  rx.learn(30000, [&](const proto::LearnReport &r) { got.push_back(r); }, l3.cb(), g.t);
  g.run(300);
  g.s.rx_set_budget = 0;  // the re-arm and every learn-off refused
  g.run(9800);
  for (int i = 0; i < 20000 && !l3.done; i++) {
    feed(g.t);
    g.run(1);
  }
  CHECK(l3.done && l3.v.error && got.size() == 1);
  g.s.rx_set_budget = -1;
}

// A receiver that acknowledges a SET and keeps nothing: the second PIN write never follows a first that did not take
// (spec 6.5, 6.6); a clear leaves PIN and management both on, a set leaves management off.
static void pin_unapplied() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  Got<PinWritten> on;
  rx.set_pin(1234, true, on.cb(), g.t);
  CHECK(g.until(on.done) && on.v.verified);
  g.s.rx_ack_unapplied = true;
  g.sent.clear();
  Got<PinWritten> c;
  rx.set_pin(0, true, c.cb(), g.t);
  CHECK(g.until(c.done) && c.v.flag_written && !c.v.pin_written && c.v.error && !g.count(0x0A, 0x10, proto::OP_SET));
  CHECK(g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0x04, 0xD2}) && g.s.value(0x0A, 0x40) == (Bytes{0xFE, 0xFD}));
  g.sent.clear();
  Got<PinWritten> p;
  rx.set_pin(77, true, p.cb(), g.t);
  CHECK(g.until(p.done) && p.v.pin_written && !p.v.flag_written && p.v.error && !g.count(0x0A, 0x40, proto::OP_SET));
}

// A receiver client on a broadcast or wildcard address writes nothing (spec 2.3)
static void oxi_unicast_writes() {
  for (link::Addr a : {link::Addr{0xFF, 0xFF}, link::Addr{0x00, 0x7F}, link::Addr{0x00, 0xFF}}) {
    Rig g;
    OxiClient rx(g.bus, a, ALL);
    Got<Written> st;
    rx.store({0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00}, 1, st.cb(), g.t);
    Got<ConfigWritten> c;
    rx.set_config_bit(9, true, c.cb(), g.t);
    Got<PinWritten> p;
    rx.set_pin(1234, true, p.cb(), g.t);
    CHECK(g.until(p.done) && st.v.error == NOT_UNICAST && !st.v.sent && p.v.error && !p.v.sent);
    CHECK(g.count(0x0A, 0x25, proto::OP_SET) == 0 && g.count(0x0A, 0x40, proto::OP_SET) == 0 && g.count(0x0A, 0x10, proto::OP_SET) == 0);
    g.ticks.push_back([&](uint32_t t) { rx.tick(t); });
    Got<LearnEnd> l;  // learn neither arms nor disarms
    rx.learn(100, [](const proto::LearnReport &) {}, l.cb(), g.t);
    CHECK(g.until(l.done) && l.v.error == NOT_UNICAST && g.count(0x0A, 0x26, proto::OP_SET) == 0);
  }
}

// An erase or enable the receiver acknowledges without applying is read back and fails; one whose ACK is lost is read
// back too (spec 4.3): sent tells the caller it may have taken it.
static void slot_write_readback() {
  Rig g;
  OxiClient rx(g.bus, RX, ALL);
  Got<Written> st;
  rx.store({0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00}, 1, st.cb(), g.t);
  CHECK(g.until(st.done) && !st.v.error);
  g.s.rx_ack_unapplied = true;
  Got<Written> e, d;
  rx.erase(1, 0x123456, e.cb(), g.t);
  rx.set_enabled(1, 0x123456, false, d.cb(), g.t);
  CHECK(g.until(d.done) && e.v.acked && e.v.sent && e.v.error && e.v.read_back && !proto::slot_empty(e.v.after.data(), e.v.after.size()));
  CHECK(d.v.acked && d.v.error && d.v.read_back && d.v.after[2] == 0x12);
  g.s.rx_ack_unapplied = false;
  g.on_rx = [](const Bytes &f) { return !is(f, 0x0A, 0x25, 0x29) && !is(f, 0x0A, 0x25, 0x39); };  // the ACK lost
  Got<Written> off;
  rx.set_enabled(1, 0x123456, false, off.cb(), g.t);
  CHECK(g.until(off.done) && off.v.error == transport::NO_ACK && off.v.sent && off.v.read_back && off.v.after[2] == 0x92);
  // A store to a fixed slot whose ACK is lost: read back the same way, and where it went is known
  const Bytes rec{0x21, 0x43, 0x05, 0x00, 0x4B, 0x01, 0x00, 0x00};
  Got<Written> s2;
  rx.store(rec, 2, s2.cb(), g.t);
  CHECK(g.until(s2.done) && s2.v.error == transport::NO_ACK && s2.v.sent && s2.v.read_back && s2.v.slot == 2);
  CHECK(s2.v.after.size() >= rec.size() && std::equal(rec.begin(), rec.end(), s2.v.after.begin()));
}

// A movement event before the go-to's ACK (or in the same input) is the motion it watches for (spec 5.2)
static void goto_motion_before_ack() {
  Rig g;
  CuClient cu(g.bus, ALL);
  g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
  Got<Goto> got;
  cu.goto_supported(CU, got.cb(), g.t);
  CHECK(g.until(got.done) && got.v.supported);
  g.s.goto_unlearned = true;  // the simulator itself sends no event: only the one injected below
  g.on_rx = [](const Bytes &f) { return !is(f, 4, 0x0F, 0x29); };
  g.on_tx = [&](const Bytes &f) {
    if (is(f, 4, 0x0F, proto::OP_SET)) {
      g.inject.push_back(link::make_frame(link::BROADCAST, CU, link::DEP, {0x04, 0x40, 0x02, 0x01, 0x20, 0x00}));
      g.inject.push_back(ack(f, 0));
    }
    return true;
  };
  Got<GotoResult> r;
  cu.go_to(CU, 500, 500, r.cb(), g.t);
  CHECK(g.until(r.done, 2000) && !r.v.error && r.v.acked && r.v.moved);
  // One before the SET left is not: the watch starts as the frame goes out
  g.on_rx = nullptr;
  g.on_tx = nullptr;
  Got<GotoResult> early;
  cu.go_to(CU, 500, 500, early.cb(), g.t);
  g.deliver(link::make_frame(link::BROADCAST, CU, link::DEP, {0x04, 0x40, 0x02, 0x01, 0x20, 0x00}));
  CHECK(g.count(4, 0x0F, proto::OP_SET) == 1);
  CHECK(g.until(early.done, 10000) && !early.v.error && early.v.acked && !early.v.moved);
}

// 04/0F (spec 5.2): the GET decides support, one SET in the exact shape, the moved window, FFFF on one leaf, forget
static void goto_position() {
  {
    Rig g;
    CuClient cu(g.bus, ALL);
    g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<GotoResult> before;
    cu.go_to(CU, 500, 500, before.cb(), g.t);
    CHECK(g.until(before.done) && before.v.error == GOTO_UNSUPPORTED && g.sent.empty());  // unknown: nothing sent
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && !got.v.error && got.v.supported && !got.v.single_leaf && got.v.value.size() == 6);
    CHECK(g.count(4, 0x0F, proto::OP_GET) == 1);
    g.sent.clear();
    Got<GotoResult> a, b;
    cu.go_to(CU, 1001, 500, a.cb(), g.t);
    CHECK(g.until(a.done) && a.v.error == GOTO_TARGET);
    cu.go_to(CU, 500, 1001, b.cb(), g.t);
    CHECK(g.until(b.done) && b.v.error == GOTO_TARGET && g.sent.empty());  // out of range: nothing sent
    Got<GotoResult> ok;
    cu.go_to(CU, 500, 500, ok.cb(), g.t);
    CHECK(g.until(ok.done, 10000) && !ok.v.error && ok.v.sent && ok.v.acked && ok.v.status == 0 && ok.v.moved);
    CHECK(g.sent.size() == 1);
    View v{g.sent[0].data(), g.sent[0].size()};
    CHECK(proto::dev(v) == 4 && proto::reg(v) == 0x0F && proto::op(v) == proto::OP_SET &&
          Bytes(proto::data(v), proto::data(v) + 6) == Bytes({0x00, 0x00, 0x01, 0xF4, 0x01, 0xF4}));
    cu.forget(CU);
    Got<GotoResult> after;
    cu.go_to(CU, 500, 500, after.cb(), g.t);
    CHECK(g.until(after.done) && after.v.error == GOTO_UNSUPPORTED && g.sent.size() == 1);  // forgotten: nothing sent
  }
  {
    Rig g;  // no learned positions: SET answers 00 and nothing moves, so no event and moved stays false
    g.s.goto_unlearned = true;
    CuClient cu(g.bus, ALL);
    g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && got.v.supported);
    Got<GotoResult> r;
    const uint32_t t0 = g.t;
    cu.go_to(CU, 500, 500, r.cb(), g.t);
    CHECK(g.until(r.done, 10000) && !r.v.error && r.v.acked && r.v.status == 0 && !r.v.moved);
    CHECK(g.t - t0 >= 3000 && g.t - t0 < 4000);  // the whole window
    CHECK(g.sent.size() == 2);  // the GET and the SET, nothing during the window
  }
  {
    Rig g;  // an event from another node does not end the window
    g.s.goto_unlearned = true;
    CuClient cu(g.bus, ALL);
    g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && got.v.supported);
    Got<GotoResult> r;
    cu.go_to(CU, 500, 500, r.cb(), g.t);
    for (int i = 0; i < 2000 && g.sent.size() < 2; i++) g.step();  // GET and SET out
    g.run(50);  // the ack arms the window
    g.inject.push_back(link::make_frame({0xFF, 0x01}, {0x00, 0x05}, link::DEP, {0x04, 0x02, 0x02, 0, 0, 0, 0, 0}));
    CHECK(g.until(r.done, 10000) && !r.v.moved);
  }
  {
    Rig g;  // pre-flashing (state 6, spec 7.1) starts the manoeuvre too
    g.s.goto_unlearned = true;
    CuClient cu(g.bus, ALL);
    g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && got.v.supported);
    Got<GotoResult> r;
    cu.go_to(CU, 500, 500, r.cb(), g.t);
    for (int i = 0; i < 2000 && g.sent.size() < 2; i++) g.step();
    g.run(50);
    g.inject.push_back(link::make_frame({0xFF, 0x01}, CU, link::DEP, {0x04, 0x02, 0x06, 0, 0, 0, 0, 0}));
    CHECK(g.until(r.done, 10000) && r.v.moved);
  }
  {
    Rig g(sim::sliding());  // one leaf: leaf 2 must be FFFF
    CuClient cu(g.bus, ALL);
    g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && got.v.supported && got.v.single_leaf);
    Got<GotoResult> bad;
    cu.go_to(CU, 500, 500, bad.cb(), g.t);
    CHECK(g.until(bad.done) && bad.v.error == GOTO_TARGET && g.sent.size() == 1);  // only the GET
    Got<GotoResult> ok;
    cu.go_to(CU, 500, 0xFFFF, ok.cb(), g.t);
    CHECK(g.until(ok.done, 10000) && !ok.v.error && ok.v.moved);
  }
  {
    Rig g(sim::barrier());  // FD: not supported, and nothing is sent
    CuClient cu(g.bus, ALL);
    g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
    Got<Goto> got;
    cu.goto_supported(CU, got.cb(), g.t);
    CHECK(g.until(got.done) && !got.v.error && !got.v.supported);
    Got<GotoResult> r;
    cu.go_to(CU, 500, 0xFFFF, r.cb(), g.t);
    CHECK(g.until(r.done) && r.v.error == GOTO_UNSUPPORTED && g.sent.size() == 1);
  }
}

// A write queued behind a go-to that saw no movement is sent (the window leaves the client's clock current)
static void goto_then_write() {
  Rig g;
  g.s.goto_unlearned = true;
  CuClient cu(g.bus, ALL);
  g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
  Got<Param> p;
  cu.read_param(CU, 4, 0x81, p.cb(), g.t);
  CHECK(g.until(p.done) && p.v.writable && p.v.desc.ok);
  Got<Goto> got;
  cu.goto_supported(CU, got.cb(), g.t);
  CHECK(g.until(got.done) && got.v.supported);
  Got<GotoResult> r;
  cu.go_to(CU, 500, 500, r.cb(), g.t);
  Got<WriteResult> w;
  cu.write_param(CU, p.v, -1, 30, false, w.cb(), g.t);
  CHECK(g.until(w.done, 20000) && w.v.sent && !w.v.error && g.s.value(4, 0x81) == Bytes{0x1E});
  CHECK(g.until(r.done, 20000) && !r.v.moved);
}

// A Stop between a queued go-to and its turn refuses it: nothing goes out (spec 5.2)
static void goto_stopped() {
  Rig g;
  CuClient cu(g.bus, ALL);
  g.ticks.push_back([&](uint32_t t) { cu.tick(t); });
  g.taps.push_back([&](char d, const uint8_t *f, size_t n, uint32_t now) { cu.tap(d, f, n, now); });
  Got<Goto> got;
  cu.goto_supported(CU, got.cb(), g.t);
  CHECK(g.until(got.done) && got.v.supported);
  Got<Node> w;
  cu.walk(CU, w.cb(), g.t);  // a long operation in front
  Got<GotoResult> r1, r2;
  cu.go_to(CU, 500, 500, r1.cb(), g.t);
  cu.go_to(CU, 600, 600, r2.cb(), g.t);
  g.run(50);
  cu.stop(CU, [](const transport::Result &) {}, g.t);
  CHECK(g.until(r1.done, 120000) && r1.v.error == STOPPED && !r1.v.sent);
  CHECK(g.until(r2.done, 120000) && r2.v.error == STOPPED && !r2.v.sent);
  CHECK(g.count(4, 0x0F, proto::OP_SET) == 0);
  // A Stop from another client of the same bus (the console's beside the hub's) refuses it too
  Got<Node> w2;
  cu.walk(CU, w2.cb(), g.t);
  Got<GotoResult> r3;
  cu.go_to(CU, 500, 500, r3.cb(), g.t);
  g.run(50);
  CuClient other(g.bus, ALL);
  other.stop(CU, [](const transport::Result &) {}, g.t);
  CHECK(g.until(r3.done, 120000) && r3.v.error == STOPPED && !r3.v.sent);
  CHECK(g.count(4, 0x0F, proto::OP_SET) == 0);
}

int main() {
  frames_cu();
  frames_oxi();
  frames_emulator();
  cu_client();
  cu_walk_details();
  refused_write_reads_back();
  walk_no_blind_get();
  no_desc_f0();
  no_replay();
  late_pages();
  cancelled_cu();
  oxi_client();
  remote_merge();
  receiver_faults();
  overlapping_edits();
  keys();
  emulator();
  write_target();
  confirm_recomputed();
  pin_needs_confirm();
  cancel_unsent_write();
  cancel_handed_out_write();
  cancel_between_read_and_write();
  config_word_shape();
  read_policy_barrier();
  learn_end_withdraws_arm();
  learn_window();
  pin_unapplied();
  slot_write_readback();
  goto_motion_before_ack();
  oxi_unicast_writes();
  destroy_with_requests();
  record_layout();
  value_sizes();
  emulator_guards();
  commands_fail_closed();
  command_list_shape();
  param_reads();
  many_indexes();
  long_menu();
  refused_receiver_writes();
  erase_memory();
  position_holes();
  goto_position();
  goto_then_write();
  goto_stopped();
  std::cout << "test_roles: " << checks << " checks passed\n";
}
