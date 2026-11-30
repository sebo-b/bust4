// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// Drives a simulated swing gate and receiver: discover, identity, status, the menu, the first 16 remote slots, and a
// remote key through the tracker. Time is virtual: one loop step is one millisecond.
#include <cstdio>
#include "bust4/proto/names.h"
#include "bust4/roles/cu.h"
#include "bust4/roles/keys.h"
#include "bust4/roles/oxi.h"
#include "sim.h"

using namespace bust4;

int main() {
  sim::Sim gate(sim::swing());
  transport::Bus bus;
  const transport::ReadOnly read_only;  // this demo only reads
  roles::CuClient cu(bus, read_only);
  roles::OxiClient rx(bus, sim::RX, read_only);
  roles::KeyTracker keys;
  uint32_t now = 0;

  bus.set_tap([&](char dir, const uint8_t *f, size_t n, uint32_t t) {
    cu.tap(dir, f, n, t);
    rx.tap(dir, f, n, t);
    proto::KeyEvent e;
    if (dir == '<' && proto::parse_key_event(link::View{f, n}, e)) {
      roles::KeyAction a = keys.feed(e, t);
      if (a.kind == roles::KeyAction::PRESS) printf("key: press, mask %02X\n", a.value);
      if (a.kind == roles::KeyAction::RELEASE) printf("key: release after %u ms\n", unsigned(a.duration));
    }
  });
  // The host loop: wire to bus and back, then the clients' timers. A real host waits for bytes or next_deadline().
  auto step = [&] {
    now++;
    gate.tick(now);
    link::Bytes f;
    while (gate.poll(now, f)) {
      f.insert(f.begin(), 0x00);  // the break
      bus.feed(f.data(), f.size(), now);
    }
    bus.tick(now);
    rx.tick(now);
    if (bus.poll_tx(now, f)) {
      bus.sent(now);
      f.insert(f.begin(), 0x00);
      gate.feed(f.data(), f.size(), now);
    }
  };
  auto run_until = [&](const bool &done) {
    while (!done) step();
  };

  bool done = false;
  cu.discover([&](const roles::Discovery &d) {
    for (auto &n : d.nodes) printf("found %02X%02X, type %02X\n", n.addr.a, n.addr.e, n.type);
    done = true;
  }, now);
  run_until(done);

  done = false;
  cu.identity(sim::CU, [&](const roles::Identity &id) {
    printf("control unit: %s %s, firmware %s, %s\n", id.maker.c_str(), id.product.c_str(), id.fw.c_str(),
           proto::automation_type_name(id.automation_type));
    done = true;
  }, now);
  run_until(done);

  done = false;
  cu.status(sim::CU, [&](const roles::Status &s) { printf("state: %s, positions:", proto::state_name(s.state)); }, now);
  cu.positions(sim::CU, [&](const roles::Positions &ps) {
    for (auto &p : ps.values) printf(" %s", p.error ? "?" : p.text.c_str());
    printf("\n");
    done = true;
  }, now);
  run_until(done);

  done = false;
  cu.walk(sim::CU, [&](const roles::Node &n) {
    for (auto &p : n.params) {
      const char *name = proto::reg_name(p.dev, p.reg);
      printf("  %02X/%02X %-32s", p.dev, p.reg, name ? name : "?");
      for (auto &v : p.values) printf(" %s", proto::format_value(p.desc, v.data(), v.size()).c_str());
      printf("\n");
    }
    done = true;
  }, now);
  run_until(done);

  done = false;
  rx.read_slots(0, 15, [](const roles::Slot &s) {
    if (!s.error && !s.empty) printf("slot %d: serial %06X, key %u, counter %u\n", s.n, unsigned(s.remote.serial),
                                     s.remote.key, s.remote.counter);
  }, [&](const roles::SlotScan &s) {
    printf("slots: %d read, %d unread\n", s.read, s.unread);
    done = true;
  }, now);
  run_until(done);

  gate.press_key(1, now);
  for (int i = 0; i < 1000; i++) step();
}
