// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// transport: the transmit contract, reply matching, paging, the blocking adapter. Fake clock except where stated.
// Run: tests/run.sh
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>
#include "bust4/proto/dep.h"
#include "bust4/proto/safety.h"
#include "bust4/transport/blocking.h"
#include "check.h"
#include "sim.h"

using namespace bust4;
using namespace bust4::transport;
using link::make_frame;
using link::ME;
using link::View;
using proto::OP_GET;
using proto::OP_SET;
using sim::CU;
using sim::RX;

namespace {

// Only the never-send floor: for tests that need frames ReadOnly refuses (paged menu, slot reads, hold-to-run).
struct Any : Policy {
  const char *check(const uint8_t *, size_t) const override { return nullptr; }
};
// Allows everything until revoked.
struct Flip : Policy {
  bool allow = true;
  const char *check(const uint8_t *, size_t) const override { return allow ? nullptr : "revoked"; }
};

// A raw-send policy as the floor sees it: lifts the protected class (spec 9.1, 04/13 and 04/11 SET).
struct Lifted : Any {
  bool lifts_protected() const override { return true; }
};

const Any ANY;
const Lifted LIFTED;
const ReadOnly RO;
const Bytes STOP = make_frame(CU, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x02));
const Bytes OPEN = make_frame(CU, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x03));
const Bytes GET_STATE = make_frame(CU, ME, link::DMP, proto::dmp_get(4, 1));

// Every event of one request.
struct Track {
  std::vector<Result::Event> ev;
  std::vector<uint32_t> at;
  Result last;
  uint32_t *clock = nullptr;
  bool done() const { return !ev.empty() && (ev.back() == Result::DONE || ev.back() == Result::FAILED); }
  bool failed(const char *why) const { return done() && ev.back() == Result::FAILED && last.error == why; }
  int count(Result::Event e) const { return int(std::count(ev.begin(), ev.end(), e)); }
  Callback cb() {
    return [this](const Result &r) {
      ev.push_back(r.event);
      at.push_back(clock ? *clock : 0);
      if (r.event == Result::DONE || r.event == Result::FAILED) last = r;
    };
  }
};

// A bus on a fake clock. Frames leave the moment poll_tx hands them out. Optionally a simulator on the far side and
// single-wire echo.
struct Rig {
  Bus bus;
  uint32_t t = 1000;
  std::vector<Bytes> wire;
  sim::Sim *sim = nullptr;
  bool echo = false;
  // Called for every frame we send; return false to keep it from the simulator.
  std::function<bool(const Bytes &)> on_tx;
  Rig() {}
  Ticket submit(Request r, Track &k, const Policy &p = RO) {
    k.clock = &t;
    return bus.submit(std::move(r), p, k.cb(), t);
  }
  void deliver(const Bytes &f) {
    Bytes b{0};
    b.insert(b.end(), f.begin(), f.end());
    bus.feed(b.data(), b.size(), t);
  }
  // One millisecond.
  void step() {
    t++;
    if (sim) {
      sim->tick(t);
      Bytes f;
      while (sim->poll(t, f)) deliver(f);
    }
    bus.tick(t);
    Bytes f;
    if (bus.poll_tx(t, f)) {
      wire.push_back(f);
      bus.sent(t);
      if (echo) deliver(f);
      bool pass = !on_tx || on_tx(f);
      if (sim && pass) {
        Bytes b{0};
        b.insert(b.end(), f.begin(), f.end());
        sim->feed(b.data(), b.size(), t);
      }
    }
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) step();
  }
  bool until(const Track &k, uint32_t max = 10000) {
    for (uint32_t i = 0; i < max && !k.done(); i++) step();
    return k.done();
  }
  int count(const Bytes &f) const { return int(std::count(wire.begin(), wire.end(), f)); }
  int count(uint8_t dev, uint8_t reg, uint8_t op) const {
    int c = 0;
    for (auto &f : wire) {
      View v{f.data(), f.size()};
      c += proto::is_dmp(v) && proto::dev(v) == dev && proto::reg(v) == reg && proto::op(v) == op;
    }
    return c;
  }
};

bool in_order(const Track &k) {  // QUEUED, then SENT for every frame, then one final event
  if (k.ev.size() < 2 || k.ev.front() != Result::QUEUED || !k.done()) return false;
  for (size_t i = 1; i + 1 < k.ev.size(); i++)
    if (k.ev[i] != Result::SENT) return false;
  return true;
}

}  // namespace

// Contract 1: never_send, then the policy, at submit and again when the frame is handed out. Retries and raw sends too.
static void checks_twice() {
  {  // the floor refuses at submit, whatever the policy
    Rig g;
    Track k;
    const Bytes boot = make_frame(CU, ME, link::DMP, proto::dmp_set(0, 0xF0, {1}));
    CHECK(g.submit(Request::send(boot), k, ANY) == 0);
    CHECK(k.ev.size() == 1 && k.done() && k.last.error && !strcmp(k.last.error, proto::never_send(boot.data(), boot.size())));
    Track k2;
    CHECK(g.submit(Request::write(CU, 4, 0x13, {0, 0}), k2, ANY) == 0 && k2.ev.size() == 1);  // 04/13 SET (spec 9.1)
    g.run(100);
    CHECK(g.wire.empty());
  }
  {  // no shipped policy lifts the protected class; one that does sends 04/13 SET, never 00/F0
    CHECK(!ANY.lifts_protected() && !RO.lifts_protected() && !AllowList({2}, {{4, 0x13}}).lifts_protected());
    Rig g;
    Track k, k2;
    const Bytes boot = make_frame(CU, ME, link::DMP, proto::dmp_set(0, 0xF0, {1}));
    CHECK(g.submit(Request::send(boot), k, LIFTED) == 0 && k.ev.size() == 1);
    CHECK(g.submit(Request::write(CU, 4, 0x13, {0, 0}), k2, LIFTED) != 0);
    g.run(100);
    CHECK(g.count(4, 0x13, OP_SET) == 1 && g.wire.size() == 1);
  }
  {  // the policy refuses at submit
    Rig g;
    Track k;
    CHECK(g.submit(Request::write(CU, 4, 0x80, {1}), k, RO) == 0 && k.ev.size() == 1 && k.done() && k.last.error);
    g.run(100);
    CHECK(g.wire.empty());
  }
  {  // permission revoked while the request waits for the line (the gap after our previous frame)
    Rig g;
    Flip p;
    Track a, b;
    g.submit(Request::send(GET_STATE), a, p);
    g.step();
    CHECK(g.wire.size() == 1);
    g.submit(Request::write(CU, 4, 0x5B, {90}), b, p);
    p.allow = false;
    g.run(50);
    CHECK(b.ev.size() == 2 && b.done() && !strcmp(b.last.error, "revoked") && g.count(4, 0x5B, OP_SET) == 0);
    Track s;  // a Stop still goes under ReadOnly
    g.submit(Request::send(STOP), s, RO);
    CHECK(g.until(s) && s.ev.back() == Result::DONE && g.count(STOP) == 1);
  }
  {  // a retry passes the same checks: revoked after the first try, the retry never goes out
    Rig g;
    Flip p;
    Track k;
    g.submit(Request::exchange(GET_STATE, Match{}, 100, 2), k, p);
    g.step();
    CHECK(g.wire.size() == 1);
    p.allow = false;
    CHECK(g.until(k) && !strcmp(k.last.error, "revoked") && g.count(GET_STATE) == 1);
  }
  {  // a raw send waiting behind an exchange
    Rig g;
    Flip p;
    Track a, b;
    g.submit(Request::exchange(GET_STATE, Match{}, 100), a, RO);
    g.submit(Request::send(OPEN), b, p);
    g.step();
    p.allow = false;
    CHECK(g.until(b) && !strcmp(b.last.error, "revoked") && g.count(OPEN) == 0 && b.count(Result::SENT) == 0);
  }
}

// Contract 2: ReadOnly and AllowList deny anything they do not name.
static void policies() {
  auto f = [](const Bytes &msg, uint8_t proto = link::DMP) { return make_frame(CU, ME, proto, msg); };
  auto ok = [](const Policy &p, const Bytes &fr) { return p.check(fr.data(), fr.size()) == nullptr; };
  CHECK(ok(RO, GET_STATE) && ok(RO, f(proto::dmp_info(4, 0x80))) && ok(RO, f(proto::dmp_get_index(4, 0x24, 1))));
  CHECK(!ok(RO, f(proto::dmp_get(0, 0x13))));   // SECRET (spec 5.1)
  CHECK(!ok(RO, f(proto::dmp_get(4, 0x0B))));   // NEVER_READ (spec 5.2)
  CHECK(ok(RO, f(proto::dmp_get(0x0A, 0x25, 0, {0, 1}))) && ok(RO, f(proto::dmp_get(0, 0x10, 0, {4}))));  // NO_SWEEP only
  CHECK(!ok(RO, f(proto::dmp_set(0x0A, 0x26, {0x64}))) && !ok(RO, f(proto::dmp_get(0x0A, 0x26))));  // learn: NEVER_READ
  CHECK(ok(RO, f(proto::dmp_info(4, 0x0B))));   // a descriptor carries no value
  CHECK(!ok(RO, f(proto::dmp_set(4, 0x80, {1}))) && !ok(RO, OPEN) && ok(RO, STOP));
  CHECK(!ok(RO, f(proto::run_command(proto::SENDER_RECEIVER, 0x02), link::DEP)));  // not the exact Stop (spec 3.6)
  CHECK(!ok(RO, f({4, 1, 0x91, 0, 0})));  // not a GET or INFO op
  const AllowList al({0x03, 0x04}, {{4, 0x80}});
  CHECK(ok(al, OPEN) && ok(al, f(proto::run_command(proto::SENDER_TOOL, 0x04), link::DEP)) && ok(al, STOP));
  CHECK(!ok(al, f(proto::run_command(proto::SENDER_TOOL, 0x01), link::DEP)));
  CHECK(!ok(al, f({0x01, 0xC1, 0x01, 0x64}, link::DEP)));  // hold-to-run is not a listed run command
  CHECK(ok(al, f(proto::dmp_set(4, 0x80, {1}))) && !ok(al, f(proto::dmp_set(4, 0x81, {1}))) && ok(al, GET_STATE));
  CHECK(!ok(al, f(proto::dmp_get(0, 0x14))));
  // the third list: SECRET GETs the owner allows, nothing else (spec 6.5)
  const AllowList sec({}, {}, {{0x0A, 0x10}, {0x0A, 0x32}, {0x0A, 0x26}});
  CHECK(ok(sec, f(proto::dmp_get(0x0A, 0x10))) && ok(sec, f(proto::dmp_get(0x0A, 0x32))) && !ok(sec, f(proto::dmp_get(0x0A, 0x33))));
  CHECK(!ok(sec, f(proto::dmp_get(0x0A, 0x26))));       // NEVER_READ stays refused even when listed
  CHECK(!ok(sec, f(proto::dmp_set(0x0A, 0x10, {0, 0, 0, 0}))) && !ok(al, f(proto::dmp_get(0x0A, 0x10))));
}

// Contract 3: Stop first. It interrupts the exchange waiting for its reply, drops queued motion, keeps queued reads.
static void stop_first() {
  {
    Rig g;  // nobody answers
    Track rd, open, hold, rd2, stop;
    g.submit(Request::read(CU, 4, 1), rd);
    g.step();
    CHECK(g.wire.size() == 1);
    g.submit(Request::send(OPEN), open, ANY);
    g.submit(Request::send(make_frame(CU, ME, link::DEP, {0x01, 0xC1, 0x01, 0x64})), hold, ANY);
    g.submit(Request::read(CU, 4, 0x80), rd2);
    g.run(5);
    g.submit(Request::send(STOP), stop);
    CHECK(rd.failed(INTERRUPTED) && rd.count(Result::SENT) == 1);
    CHECK(open.failed(DROPPED) && hold.failed(DROPPED) && open.count(Result::SENT) == 0 && !rd2.done());
    CHECK(g.until(stop) && stop.ev == (std::vector<Result::Event>{Result::QUEUED, Result::SENT, Result::DONE}));
    CHECK(g.wire.size() == 2 && g.wire[1] == STOP);
    g.run(3000);
    CHECK(rd2.failed(NO_REPLY) && in_order(rd2) && rd2.count(Result::SENT) == 3);
    CHECK(g.count(GET_STATE) == 1 && g.count(OPEN) == 0);  // the interrupted read's retries never went out
    CHECK(in_order(rd) && in_order(stop));
    CHECK(stop.at[0] < stop.at[1]);  // queued and sent are separate events
  }
  {  // Stop while the read's frame is still on the wire: the read fails once the frame has left
    Rig g;
    Track rd, stop;
    g.submit(Request::read(CU, 4, 1), rd);
    Bytes f;
    CHECK(g.bus.poll_tx(g.t, f) && f == GET_STATE);
    g.submit(Request::send(STOP), stop);
    CHECK(!rd.done());
    g.bus.sent(++g.t);
    CHECK(rd.failed(INTERRUPTED) && rd.ev == (std::vector<Result::Event>{Result::QUEUED, Result::SENT, Result::FAILED}));
    g.wire.push_back(f);
    CHECK(g.until(stop) && g.wire.back() == STOP);
  }
  {  // a SET waiting for its acknowledgement: interrupted, and its SENT says it went out
    Rig g;
    Track w, stop;
    g.submit(Request::write(CU, 4, 0x80, {1}), w, ANY);
    g.step();
    g.submit(Request::send(STOP), stop);
    CHECK(w.failed(INTERRUPTED) && w.count(Result::SENT) == 1);
  }
}

// Contract 4: 3 ms quiet line, 20 ms after our last frame, BUS_BUSY after 100 ms (1000 ms for a Stop), never late.
static void line_discipline() {
  {  // quiet line
    Rig g;
    const uint8_t junk = 0xAA;
    g.bus.feed(&junk, 1, g.t);
    Track k;
    g.submit(Request::send(GET_STATE), k);
    Bytes f;
    CHECK(!g.bus.poll_tx(g.t + 1, f) && !g.bus.poll_tx(g.t + 2, f) && g.bus.poll_tx(g.t + 3, f));
  }
  {  // gap after our own frame; send-only frames respect it too
    Rig g;
    Track a, b;
    g.submit(Request::send(GET_STATE), a);
    g.submit(Request::send(STOP), b);  // Stop first, so it goes first
    g.step();
    const uint32_t t0 = g.t;
    CHECK(g.wire.size() == 1 && g.wire[0] == STOP);
    CHECK(g.bus.next_deadline(g.t) == t0 + TX_GAP_MS);
    g.run(TX_GAP_MS - 1);
    CHECK(g.wire.size() == 1);
    g.step();
    CHECK(g.wire.size() == 2 && g.t - t0 == TX_GAP_MS);
  }
  {  // a line that never goes quiet (spec 2.4): nothing goes out, and nothing pretends to
    Rig g;
    const uint8_t junk = 0xAA;
    auto busy = [&](uint32_t ms) {
      for (uint32_t i = 0; i < ms; i++) {
        g.t++;
        g.bus.feed(&junk, 1, g.t);
        Bytes f;
        if (g.bus.poll_tx(g.t, f)) g.wire.push_back(f);
      }
    };
    Track get, stop, retried;
    const uint32_t t0 = g.t;
    g.submit(Request::send(GET_STATE), get);
    busy(150);
    CHECK(get.failed(BUS_BUSY) && get.at.back() - t0 == BUSY_MS && get.count(Result::SENT) == 0);
    const uint32_t t1 = g.t;
    g.submit(Request::send(STOP), stop);
    busy(1100);
    CHECK(stop.failed(BUS_BUSY) && stop.at.back() - t1 == BUSY_STOP_MS);
    g.submit(Request::exchange(GET_STATE, Match{}, 100, 2), retried);  // each try waits for the line again
    busy(400);
    CHECK(retried.failed(BUS_BUSY) && g.wire.empty());
    CHECK(g.bus.counters().busy == 5);
    g.t += 10;  // quiet again: asking again is fine, nothing went out before
    Track again;
    g.submit(Request::send(GET_STATE), again);
    CHECK(g.until(again) && again.ev.back() == Result::DONE && g.wire.size() == 1);
  }
}

// Contract 5: one exchange on the wire at a time, FIFO apart from Stop.
static void one_at_a_time() {
  Rig g;  // nobody answers
  Track a, b, c;
  Request r = Request::read(CU, 4, 1);
  r.retries = 0;
  g.submit(std::move(r), a);
  g.submit(Request::send(make_frame(link::BROADCAST, ME, link::DMP, proto::dmp_get(0, 4))), b);
  g.submit(Request::read(CU, 4, 0x80), c);
  g.run(REPLY_MS);
  CHECK(g.wire.size() == 1 && !a.done());
  g.run(30);
  CHECK(a.failed(NO_REPLY) && b.done() && g.wire.size() == 3);  // b after a's wait, c TX_GAP_MS after b
  CHECK(b.at.back() - a.at.back() == 0 && c.at[1] - b.at.back() == TX_GAP_MS);
  CHECK(g.wire[2] == make_frame(CU, ME, link::DMP, proto::dmp_get(4, 0x80)));
}

// Contract 6: every frame FROM our own address is our own traffic heard back (spec 2.4): never a reply.
static void own_echo() {
  Rig g;
  g.echo = true;
  Track k;
  // A frame to ourselves would answer itself if its echo were matched.
  const Bytes self = make_frame(ME, ME, link::DEP, {0x01, 0x05, 0x00, 0x00});
  g.submit(Request::exchange(self, Match{}, 100), k, ANY);
  CHECK(g.until(k) && k.failed(NO_REPLY));
  CHECK(g.bus.counters().echo == 1 && g.bus.counters().rx == 0 && g.bus.counters().tx == 1);
  // Further copies, and other frames from our address (tool bit cleared too), are dropped the same way.
  Track k2;
  g.submit(Request::exchange(self, Match{}, 100), k2, ANY);
  g.step();
  g.deliver(self);
  g.deliver(make_frame(ME, {ME.a, uint8_t(ME.e & 0x7F)}, link::DEP, {0x01, 0x06, 0x00, 0x00}));
  CHECK(g.until(k2) && k2.failed(NO_REPLY) && g.bus.counters().echo == 4 && g.bus.counters().rx == 0);
  // The same message from another node is a reply.
  Track k3;
  g.submit(Request::exchange(self, Match{}, 100), k3, ANY);
  g.step();
  g.deliver(make_frame(ME, CU, link::DEP, {0x01, 0x05, 0x00, 0x00}));
  CHECK(g.until(k3) && k3.ev.back() == Result::DONE && k3.last.replies.size() == 1);
}

// Contract 7: reset fails every queued and in-flight request and drops queued motion.
static void reset_fails_all() {
  Rig g;
  Track rd, open, rd2, tx;
  g.submit(Request::read(CU, 4, 1), rd);
  g.step();
  g.submit(Request::send(OPEN), open, ANY);
  g.submit(Request::read(CU, 4, 0x80), rd2);
  g.bus.reset(g.t);
  CHECK(rd.failed(BUS_RESET) && open.failed(BUS_RESET) && rd2.failed(BUS_RESET));
  g.run(2000);
  CHECK(g.wire.size() == 1);
  // a frame handed out and never confirmed: reset frees the line all the same
  g.submit(Request::send(GET_STATE), tx);
  Bytes f;
  CHECK(g.bus.poll_tx(g.t, f));
  g.bus.reset(g.t);
  CHECK(tx.failed(BUS_RESET));
  Track after;
  g.t += TX_GAP_MS;
  g.submit(Request::send(GET_STATE), after);
  CHECK(g.until(after) && after.ev.back() == Result::DONE);
}

// Reply matching (spec 4.2-4.4, 6.3): a late reply for another slot, a stale GET reply in place of a SET acknowledgement,
// a reply for another index, a raw request from another source address, a collected broadcast.
static void reply_matching() {
  {
    sim::Sim s;
    s.inject_truncated = false;
    Rig g;
    g.sim = &s;
    Bytes last_slot0;
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      // a late answer for slot 0 turns up just as slot 1 is asked for
      if (proto::is_dmp(v) && proto::reg(v) == 0x25 && proto::data_len(v) == 2 && proto::data(v)[1] == 1) {
        Bytes stale = make_frame(ME, RX, link::DMP, {0x0A, 0x25, 0x01, 0x0A, 0x00, 0x00, 0x00, 1, 1, 0, 0, 5, 0, 0, 0});
        g.deliver(stale);
      }
      return true;
    };
    Track k;
    g.submit(Request::read(RX, 0x0A, 0x25, OP_GET, {0, 1}, 2), k, ANY);
    CHECK(g.until(k) && k.ev.back() == Result::DONE);
    CHECK(k.last.value == (Bytes{0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}));
  }
  {  // the SET is lost and an old GET reply turns up instead: not an acknowledgement
    Rig g;
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      if (proto::is_dmp(v) && proto::op(v) == OP_SET) g.deliver(make_frame(ME, CU, link::DMP, {4, 0x80, 0x19, 1, 0, 1}));
      return true;
    };
    Track k;
    g.submit(Request::write(CU, 4, 0x80, {1}), k, ANY);
    CHECK(g.until(k) && k.failed(NO_ACK) && g.count(4, 0x80, OP_SET) == 1);
  }
  {  // indexed read: the reply for the other index is not this one
    Rig g;
    g.on_tx = [&](const Bytes &) {
      g.deliver(make_frame(ME, CU, link::DMP, {4, 0x24, 0x19, 2, 0, 0, 0x0F}));
      return true;
    };
    Track k;
    Request r = Request::read_index(CU, 4, 0x24, 1);
    r.retries = 0;
    g.submit(std::move(r), k);
    CHECK(g.until(k) && k.failed(NO_REPLY));
  }
  {  // MC800 CHA00b: end one too high on a 1-byte value (spec 4.2): only the descriptor size lets it pass
    for (size_t size : {size_t(0), size_t(1), size_t(2)}) {
      Rig g;
      g.on_tx = [&](const Bytes &) {
        g.deliver(make_frame(ME, CU, link::DMP, {4, 0x8D, 0x19, 2, 0, 0x32}));
        return true;
      };
      Track k;
      Request r = Request::read(CU, 4, 0x8D);
      r.retries = 0;
      r.size = size;
      g.submit(std::move(r), k);
      if (size == 1) CHECK(g.until(k) && k.ev.back() == Result::DONE && k.last.value == Bytes{0x32});
      else CHECK(g.until(k) && k.failed(NO_REPLY));
    }
  }
  {  // a raw request from another source gets its reply, addressed there
    sim::Sim s;
    Rig g;
    g.sim = &s;
    const Addr other{0x00, 0x81};
    Match m;
    m.me = other;
    Track k;
    g.submit(Request::exchange(make_frame(CU, other, link::DMP, proto::dmp_get(4, 1)), m, 300), k);
    CHECK(g.until(k) && k.ev.back() == Result::DONE && k.last.replies.size() == 1);
  }
  {  // a default Match takes replies to the bus's own address, whatever it is
    const Addr other{0x00, 0x81};
    Bus b(other);
    Track k;
    uint32_t t = 1000;
    k.clock = &t;
    b.submit(Request::exchange(make_frame(CU, other, link::DMP, proto::dmp_get(4, 1)), Match{}, 300), RO, k.cb(), t);
    Bytes f;
    for (int i = 0; i < 100 && !b.poll_tx(t, f); i++) t++;
    b.sent(t);
    Bytes in{0};
    const Bytes reply = make_frame(other, CU, link::DMP, {4, 1, 0x19, 0, 0, 1});
    in.insert(in.end(), reply.begin(), reply.end());
    b.feed(in.data(), in.size(), t + 5);
    CHECK(k.ev.back() == Result::DONE && k.last.replies.size() == 1);
  }
  {  // collect: every reply of the window, here a broadcast WHO answered by both nodes
    sim::Sim s;
    Rig g;
    g.sim = &s;
    Match m;
    m.dmp = true;
    m.dev = 0;
    m.reg = 4;
    m.op = OP_GET;
    Track k;
    g.submit(Request::exchange(make_frame(link::BROADCAST, ME, link::DMP, proto::dmp_get(0, 4)), m, 300, 0, true), k);
    CHECK(g.until(k) && k.ev.back() == Result::DONE && k.last.replies.size() == 2);
  }
}

// Paged reads (spec 4.2): a stale final page of an older read, and an offset that does not advance.
static void late_pages() {
  const Bytes stale_tail = {0, 0x10, 0x19, 148, 0, 0x31, 0x80, 0x31, 0x81, 0, 0};
  auto menu = [] { return Request::read(CU, 0, 0x10, OP_GET, {4}); };
  {  // the real answer never comes: a failed read, not a short menu
    sim::Sim s;
    s.inject_truncated = false;
    Rig g;
    g.sim = &s;
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      if (proto::reg(v) != 0x10 || proto::off(v) != 0) return true;
      g.deliver(make_frame(ME, CU, link::DMP, stale_tail));
      return false;
    };
    Track k;
    g.submit(menu(), k, ANY);
    CHECK(g.until(k) && k.failed(NO_REPLY) && k.last.value.empty() && k.count(Result::SENT) == 3);
  }
  {  // it comes right behind the stale page: the stale one is ignored
    sim::Sim s, clean;
    Rig g;
    g.sim = &s;
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      if (proto::reg(v) == 0x10 && proto::off(v) == 0) g.deliver(make_frame(ME, CU, link::DMP, stale_tail));
      return true;
    };
    Track k;
    g.submit(menu(), k, ANY);
    CHECK(g.until(k) && k.ev.back() == Result::DONE && k.last.value == sim::swing().menu);
    CHECK(k.count(Result::SENT) == 2);  // two pages
  }
  {  // more promised, offset going nowhere: a partial value is no value
    Rig g;
    g.on_tx = [&](const Bytes &) {
      g.deliver(make_frame(ME, CU, link::DMP, {0, 0x10, 0x18, 0, 0}));
      return true;
    };
    Track k;
    g.submit(menu(), k, ANY);
    CHECK(g.until(k) && k.failed(BAD_PAGES) && k.last.value.empty());
  }
  // F0 ends an INFO at once (spec 4.5): its data stays for the caller to see, and an F0 page after a status-0 one is a
  // malformed answer, not a descriptor
  for (int c = 0; c < 2; c++) {
    Rig g;
    int n = 0;
    g.on_tx = [&](const Bytes &) {
      const bool f0 = c == 0 || n++ > 0;
      g.deliver(make_frame(ME, CU, link::DMP, f0 ? Bytes{4, 0x81, 0x08, uint8_t(c ? 4 : 2), 0xF0, 1, 0} : Bytes{4, 0x81, 0x08, 2, 0, 1, 0}));
      return true;
    };
    Track k;
    g.submit(Request::read(CU, 4, 0x81, proto::OP_INFO), k, ANY);
    CHECK(g.until(k) && k.count(Result::SENT) == c + 1);
    CHECK(c ? k.failed(BAD_PAGES) : k.ev.back() == Result::DONE && k.last.status == 0xF0 && k.last.value == Bytes({1, 0}));
  }
}

// A SET is sent once (spec 2.4, 4.3), and silence is not a failure, it is an unknown outcome.
static void no_set_replay() {
  sim::Sim s;
  Rig g;
  g.sim = &s;
  g.on_tx = [](const Bytes &f) {
    View v{f.data(), f.size()};
    return !(proto::is_dmp(v) && proto::op(v) == OP_SET);  // the acknowledgement is lost: the SET never arrives
  };
  Track k;
  Request r = Request::write(CU, 4, 0x80, {0});
  r.retries = 5;  // ignored for a SET
  g.submit(std::move(r), k, ANY);
  g.run(3000);
  CHECK(k.failed(NO_ACK) && g.count(4, 0x80, OP_SET) == 1 && in_order(k));
}

// Virtual ms from submit(Stop) to poll_tx handing it out, with a read in flight, a queued SET, a queued raw send and an
// entity-style command waiting.
static void stop_latency() {
  const AllowList al({0x03}, {{4, 0x80}});
  uint32_t worst = 0;
  for (uint32_t delay = 0; delay <= 40; delay++) {
    Rig g;  // the read is never answered: the worst case for an exchange in flight
    Track rd, set, raw, open, stop;
    g.submit(Request::read(CU, 4, 1), rd);
    g.step();
    g.run(delay);
    g.submit(Request::write(CU, 4, 0x80, {1}), set, al);
    g.submit(Request::exchange(make_frame(CU, ME, link::DMP, proto::dmp_get(4, 0x81)), Match{}, 300), raw);
    g.submit(Request::send(OPEN), open, al);
    const uint32_t t0 = g.t;
    g.submit(Request::send(STOP), stop);
    CHECK(g.until(stop, 2000) && stop.ev.back() == Result::DONE);
    const uint32_t took = stop.at[1] - t0;
    worst = std::max(worst, took);
    CHECK(took <= 25);
    CHECK(rd.failed(INTERRUPTED) && open.failed(DROPPED) && !set.done() && !raw.done());
    g.run(3000);
    CHECK(set.done() && raw.done());  // the rest goes out after it
  }
  std::cout << "Stop latency behind a read in flight, quiet line: worst " << worst << " virtual ms\n";
  {  // the line stays busy: BUS_BUSY within 1000 ms, never sent late
    Rig g;
    Track rd, stop;
    g.submit(Request::read(CU, 4, 1), rd);
    g.step();
    const uint8_t junk = 0x11;
    const uint32_t t0 = g.t;
    g.submit(Request::send(STOP), stop);
    for (int i = 0; i < 1500; i++) {
      g.t++;
      if (g.t - t0 < 1200) g.bus.feed(&junk, 1, g.t);
      Bytes f;
      if (g.bus.poll_tx(g.t, f)) g.wire.push_back(f);
    }
    CHECK(stop.failed(BUS_BUSY) && stop.at.back() - t0 == BUSY_STOP_MS && g.count(STOP) == 0);
    std::cout << "Stop on a busy line: BUS_BUSY after " << stop.at.back() - t0 << " virtual ms, not sent\n";
  }
}

// poll_tx delivers pending callbacks before it picks a frame: a callback that revokes a policy or submits a Stop in the
// same call is obeyed.
static void handoff_after_callbacks() {
  for (int stop = 0; stop < 2; stop++) {
    Rig g;
    Flip p;
    Track b, st;
    bool a_failed = false;
    const uint32_t t0 = g.t;
    g.bus.submit(Request::send(GET_STATE), RO, [&](const Result &r) {
      if (r.event != Result::FAILED) return;
      a_failed = true;
      if (stop) g.submit(Request::send(STOP), st);
      else p.allow = false;
    }, t0);
    g.submit(Request::write(CU, 4, 0x80, {1}), b, p);
    const uint8_t junk = 0xAA;
    for (uint32_t t = t0 + 1; t <= t0 + BUSY_MS - 4; t++) g.bus.feed(&junk, 1, t);
    CHECK(!a_failed);
    Bytes f;
    g.t = t0 + BUSY_MS;  // A runs out of time inside this poll_tx, and the line is quiet again
    const bool out = g.bus.poll_tx(g.t, f);
    CHECK(a_failed);
    if (stop) {
      CHECK(out && f == STOP && !b.done());
    } else {
      CHECK(!out && b.done() && !strcmp(b.last.error, "revoked") && b.count(Result::SENT) == 0);
    }
  }
}

// Only DMP GET and INFO frames are repeated, whatever the request kind (spec 2.4).
static void no_replay_by_frame() {
  const AllowList al({0x03}, {{4, 0x80}});
  Rig g;
  g.on_tx = [&](const Bytes &) { return true; };  // nobody answers
  Match m;
  m.dmp = true;
  m.dev = 4;
  m.reg = 0x80;
  m.op = OP_SET;
  const Bytes set = make_frame(CU, ME, link::DMP, proto::dmp_set(4, 0x80, {1}));
  Track a, b, c;
  g.submit(Request::exchange(set, m, 100, 1), a, al);
  CHECK(g.until(a) && a.failed(NO_REPLY) && g.count(set) == 1);
  g.submit(Request::exchange(OPEN, Match{}, 100, 2), b, al);
  CHECK(g.until(b) && b.failed(NO_REPLY) && g.count(OPEN) == 1);
  CHECK(g.submit(Request::read(CU, 4, 0x80, OP_SET, {1}), c, ANY) == 0 && c.done() && c.last.error);
  g.run(100);
  CHECK(g.count(4, 0x80, OP_SET) == 1);
}

// A Stop is send-only whatever it was submitted as: never waits for a reply, never repeated.
static void stop_send_only() {
  Rig g;
  Track a, b;
  g.submit(Request::exchange(STOP, Match{}, REPLY_MS, 2), a);
  g.submit(Request::exchange(STOP, Match{}, REPLY_MS, 2), b);
  CHECK(g.until(b, 2000) && a.ev.back() == Result::DONE && b.ev.back() == Result::DONE);
  CHECK(b.at[2] - a.at[2] == TX_GAP_MS && g.count(STOP) == 2);
}

// Queued receiver key frames and a go-to-position SET are motion too (spec 3.6, 5.2); the Stop drops them, not the read.
static void motion_purge() {
  Rig g;
  Track rd, key1, key2, rd2, go_to, stop;
  g.submit(Request::read(CU, 4, 1), rd);
  g.step();
  g.submit(Request::send(make_frame(CU, ME, link::DEP, {0x0A, 0x81, 0x01, 0x80})), key1, ANY);
  g.submit(Request::send(make_frame(CU, ME, link::DEP, {0x0A, 0x82, 0x05, 0x80})), key2, ANY);
  g.submit(Request::write(CU, 4, 0x0F, {0x00, 0x00, 0x01, 0xF4, 0x01, 0xF4}), go_to, ANY);
  g.submit(Request::read(CU, 4, 0x80), rd2);
  // The SETs spec 9.1 says act at once (04/0B moves the gate); an ordinary SET stays.
  Track learn, search, erase, plain;
  g.submit(Request::write(CU, 4, 0x0B, {0x01}), learn, ANY);
  g.submit(Request::write(CU, 4, 0x0A, {0x01}), search, ANY);
  g.submit(Request::write(CU, 4, 0x0C, {0x01}), erase, ANY);
  g.submit(Request::write(CU, 4, 0x81, {0x01}), plain, ANY);
  g.submit(Request::send(STOP), stop);
  CHECK(key1.failed(DROPPED) && key2.failed(DROPPED) && go_to.failed(DROPPED) && !rd2.done());
  CHECK(learn.failed(DROPPED) && search.failed(DROPPED) && erase.failed(DROPPED) && !plain.done());
  CHECK(g.until(plain) && g.count(4, 0x0B, OP_SET) == 0 && g.count(4, 0x0A, OP_SET) == 0 && g.count(4, 0x0C, OP_SET) == 0);
  // Raw frames with a PROTO spec 2.2 does not define are read as the floor reads them (low nibble): still motion
  Rig r;
  Track rd3, stop2;
  r.submit(Request::read(CU, 4, 1), rd3);
  r.step();
  std::vector<Track> odd(6);
  const Bytes open_msg = proto::run_command(proto::SENDER_TOOL, 0x03);
  int k = 0;
  for (uint8_t pr : {0x11, 0x21, 0x81}) r.submit(Request::send(make_frame(CU, ME, pr, open_msg)), odd[k++], LIFTED);
  r.submit(Request::send(make_frame(CU, ME, 0x18, proto::dmp_set(4, 0x0B, {1}))), odd[k++], LIFTED);
  for (uint8_t op : {0xE9, 0xB9})
    r.submit(Request::send(make_frame(CU, ME, link::DMP, {0x04, 0x0B, op, 0x00, 0x01, 0x01})), odd[k++], LIFTED);
  r.submit(Request::send(STOP), stop2);
  for (auto &o : odd) CHECK(o.failed(DROPPED));
}

// A Stop whose echo does not come back on a line that echoes (a collision, spec 2.4) is sent once more, only once;
// with its echo, or on separate TX/RX lines (no echo ever heard), once.
static void stop_echo() {
  for (int c = 0; c < 3; c++) {  // 0: echo intact, 1: echo lost, 2: no echo on this line at all
    Rig g;
    g.echo = c != 2;
    Track rd, st;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    if (c == 1) g.echo = false;
    g.submit(Request::send(STOP), st);
    g.run(200);
    CHECK(st.ev.back() == Result::DONE && g.count(STOP) == (c == 1 ? 2 : 1) && g.bus.counters().stop_resent == (c == 1 ? 1u : 0u));
  }  for (int c = 0; c < 4; c++) {
    // 0: the host stalls past the due time with the intact echo in its input: judged after it is read, not resent.
    // 1: echo lost, the next command asked within the window: the Stop is not sent over it. 2: only a read asked:
    // still resent. 3: the port reset in the window: nothing of before is resent.
    Rig g;
    g.echo = true;
    Track rd, st, next;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    g.echo = false;
    g.submit(Request::send(STOP), st);
    for (int i = 0; i < 100 && !g.count(STOP); i++) g.step();
    CHECK(g.count(STOP) == 1);
    if (c == 0) {
      g.t += 200;
      g.deliver(STOP);
    }
    if (c == 1) g.submit(Request::send(OPEN), next, ANY);
    if (c == 2) g.submit(Request::read(CU, 4, 1), next);
    if (c == 3) g.bus.reset(g.t);
    g.run(200);
    CHECK(g.count(STOP) == (c == 2 ? 2 : 1) && g.bus.counters().stop_resent == (c == 2 ? 1u : 0u));
    if (c == 1) CHECK(g.count(OPEN) == 1 && g.wire.back() == OPEN);
  }
  // Each Stop keeps its own check: a Stop to another unit, echoed, and a receiver write (no motion) leave a lost echo's
  // check on; motion to another unit too. The Stop stays open until it was sent again (its policy with it).
  const Bytes STOP5 = make_frame({0x00, 0x05}, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x02));
  const Bytes OPEN5 = make_frame({0x00, 0x05}, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x03));
  // All endpoints of series 1: the wildcard is in the endpoint only, series 1 is not series 0 (spec 2.3)
  const Bytes OPEN1 = make_frame({0x01, 0x7F}, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x03));
  for (int c = 0; c < 4; c++) {
    Rig g;
    g.echo = true;
    Track rd, st, b, w;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    g.echo = false;  // the Stop to 0003 collides, everything after it echoes
    g.on_tx = [&](const Bytes &) {
      g.echo = true;
      return true;
    };
    g.submit(Request::send(STOP), st);
    for (int i = 0; i < 100 && !g.count(STOP); i++) g.step();
    CHECK(g.count(STOP) == 1 && st.ev.back() == Result::SENT);
    if (c == 0) g.submit(Request::send(STOP5), b);
    if (c == 1) g.submit(Request::write(RX, 0x0A, 0x40, {0x00, 0x01}), w, ANY);
    if (c == 2) g.submit(Request::send(OPEN5), b, ANY);
    if (c == 3) g.submit(Request::send(OPEN1), b, ANY);
    g.run(200);
    CHECK(g.count(STOP) == 2 && g.bus.counters().stop_resent == 1 && st.ev.back() == Result::DONE && in_order(st));
    CHECK(std::count(st.ev.begin(), st.ev.end(), Result::SENT) == 2);
  }
  {  // Stop, then motion to the same unit while the Stop still waits to go out: the Stop goes once, never after it
    Rig g;
    g.echo = true;
    Track rd, st, op;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    g.echo = false;
    g.submit(Request::send(STOP), st);
    g.submit(Request::send(OPEN), op, ANY);
    g.run(200);
    CHECK(g.count(STOP) == 1 && g.wire.back() == OPEN && st.ev.back() == Result::DONE);
  }
  for (int c = 0; c < 2; c++) {  // that motion withdrawn (0) or its permission revoked (1) before it left: the Stop's
    // check stays on, so its lost echo still sends it again
    Rig g;
    g.echo = true;
    Track rd, st, op;
    Flip p;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    g.echo = false;
    g.submit(Request::send(STOP), st);
    const Ticket t = g.submit(Request::send(OPEN), op, p);
    if (c == 0) g.bus.cancel(t);
    else p.allow = false;
    g.run(200);
    CHECK(g.count(OPEN) == 0 && g.count(STOP) == 2 && g.bus.counters().stop_resent == 1 && st.ev.back() == Result::DONE);
  }
  {  // The second try comes due while another request's frame is on the wire: that one gives way once it has left
    Rig g;
    g.echo = true;
    Track rd, st, k;
    g.submit(Request::send(GET_STATE), rd);
    g.until(rd);
    g.echo = false;
    g.submit(Request::send(STOP), st);
    for (int i = 0; i < 100 && !g.count(STOP); i++) g.step();
    g.submit(Request::read(CU, 4, 1), k);
    Bytes f;
    for (int i = 0; i < 100 && !g.bus.poll_tx(g.t, f); i++) g.t++;
    CHECK((f != STOP && View{f.data(), f.size()}.proto() == link::DMP));
    g.t += 60;  // past the echo's due time, the read still on the wire
    g.bus.tick(g.t);
    g.bus.sent(g.t);
    CHECK(k.failed(INTERRUPTED));
    g.run(50);
    CHECK(g.count(STOP) == 2 && st.ev.back() == Result::DONE);
  }
}

// A host that stalled is not a busy line: a Stop first polled long after it was submitted goes out on a quiet line
// instead of failing BUS_BUSY.
static void stalled_host() {
  Rig g;
  Track stop;
  g.submit(Request::send(STOP), stop);
  g.t += 2000;  // nobody polled for 2 s
  g.step();
  CHECK(g.wire.size() == 1 && g.wire[0] == STOP && stop.ev.back() == Result::DONE && g.bus.counters().busy == 0);
  // The same stall with a frame that came in during it (a moving gate's movement event, spec 3.5), fed before the
  // next poll_tx: the line is busy for a moment, the Stop still goes out
  Rig h;
  Track st2;
  h.submit(Request::send(STOP), st2);
  h.t += 1500;
  h.deliver(make_frame(link::BROADCAST, CU, link::DEP, {0x04, 0x40, 0x02, 0x01, 0x20, 0x00}));
  CHECK(h.until(st2, 50) && st2.ev.back() == Result::DONE && h.wire.size() == 1 && h.wire[0] == STOP && h.bus.counters().busy == 0);
}

// A SET is acknowledged only by a final ack, 29 or 39 on receivers (spec 4.2).
static void set_ack_run() {
  for (uint8_t run : {0x28, 0x29, 0x39}) {
    Rig g;
    g.on_tx = [&](const Bytes &) {
      g.deliver(make_frame(ME, CU, link::DMP, {4, 0x80, run, 0, 0}));
      return true;
    };
    Track k;
    g.submit(Request::write(CU, 4, 0x80, {1}), k, ANY);
    CHECK(g.until(k));
    CHECK(run == 0x28 ? k.failed(NO_ACK) : k.ev.back() == Result::DONE && k.last.status == 0);
  }
}

// An echoed paged read: page 2 carries no echo, so its end offset must fit (spec 4.2).
static void echoed_pages() {
  for (int good = 0; good < 2; good++) {
    Rig g;
    g.on_tx = [&](const Bytes &f) {
      View v{f.data(), f.size()};
      if (!proto::off(v)) {
        Bytes page{0x0A, 0x25, 0x18, 10, 0, 0, 1, 1, 1, 0, 0, 5, 0, 0, 0};
        g.deliver(make_frame(ME, RX, link::DMP, page));
      } else if (!good) {  // an old single-page reply, 14 bytes ending at 14
        Bytes old{0x0A, 0x25, 0x01, 14, 0};
        old.insert(old.end(), 14, 0x33);
        g.deliver(make_frame(ME, RX, link::DMP, old));
      } else {
        g.deliver(make_frame(ME, RX, link::DMP, {0x0A, 0x25, 0x01, 14, 0, 7, 7, 7, 7}));
      }
      return true;
    };
    Track k;
    g.submit(Request::read(RX, 0x0A, 0x25, OP_GET, {0, 1}, 2), k, ANY);
    CHECK(g.until(k));
    if (good) CHECK(k.ev.back() == Result::DONE && k.last.value.size() == 14 && k.last.value[13] == 7);
    else CHECK(k.failed(NO_REPLY) && k.count(Result::SENT) == 4);
  }
}

// A deadline that has passed wins over a reply framed at or after it.
static void deadline_before_reply() {
  for (uint32_t late : {499u, 500u, 501u}) {
    Rig g;
    g.t = 99;
    Track k;
    g.submit(Request::write(CU, 4, 0x80, {1}), k, ANY);
    g.step();
    CHECK(g.t == 100 && g.wire.size() == 1);
    g.t = 100 + late;
    g.deliver(make_frame(ME, CU, link::DMP, {4, 0x80, 0x29, 0, 0}));
    CHECK(k.done() && (late < REPLY_MS ? k.ev.back() == Result::DONE : k.failed(NO_ACK)));
  }
  {  // a collect window is closed at its deadline
    Rig g;
    Track k;
    g.submit(Request::exchange(GET_STATE, Match{}, 500, 0, true), k);
    g.step();
    g.t += 500;
    g.deliver(make_frame(ME, CU, link::DMP, {4, 1, 0x19, 4, 0, 5, 0xFF, 0, 0}));
    CHECK(k.failed(NO_REPLY));
  }
  {  // a reply wait is capped at MAX_WAIT_MS
    Rig g;
    Track k;
    g.submit(Request::exchange(GET_STATE, Match{}, 0xFFFFFFF0u), k);
    g.run(MAX_WAIT_MS + 1);
    CHECK(k.failed(NO_REPLY));
  }
}

// next_deadline: now when a frame may go now; else when the line frees, capped by the busy and reply deadlines.
static void deadlines() {
  Bus b;
  Track k1, k2;
  const uint32_t t = 5000;
  b.submit(Request::send(GET_STATE), RO, k1.cb(), t);
  CHECK(b.next_deadline(t) == t);  // fresh quiet bus, ready request
  Bytes f;
  CHECK(b.poll_tx(t, f));
  CHECK(b.next_deadline(t) == t + MAX_WAIT_MS);  // frame on the wire: nothing to do until sent()
  b.sent(t + 10);
  b.submit(Request::send(GET_STATE), RO, k2.cb(), t + 15);
  CHECK(b.next_deadline(t + 15) == t + 10 + TX_GAP_MS);  // quiet, but the gap has not passed
  const uint8_t junk = 0xAA;
  b.feed(&junk, 1, t + 29);
  CHECK(b.next_deadline(t + 29) == t + 29 + QUIET_MS);  // the quiet deadline is the later one now
  CHECK(b.now() == t + 29);  // the latest time passed in
  CHECK(b.next_deadline(t + 32) == t + 32);
}

// Callbacks may call back into the bus: a request submitted and cancelled from inside a callback.
static void reentrant() {
  Rig g;
  Track second, third;
  Ticket t3 = 0;
  g.submit(Request::send(GET_STATE), second);
  Track first;
  first.clock = &g.t;
  auto inner = first.cb();
  g.bus.submit(Request::send(GET_STATE), RO, [&](const Result &r) {
    inner(r);
    if (r.event == Result::DONE) {
      third.clock = &g.t;
      t3 = g.bus.submit(Request::send(STOP), RO, third.cb(), g.t);
      g.bus.cancel(t3);
    }
  }, g.t);
  g.run(200);
  CHECK(first.done() && second.done() && t3 && third.failed(CANCELLED) && in_order(third));
}

// A silent line on the real clock. write() can be made to block until released.
struct Silent : Port {
  std::atomic<int> writes{0};
  std::atomic<bool> hold{false}, in_write{false};
  std::vector<std::pair<uint32_t, uint32_t>> spans;  // start and end of each write
  Bytes last;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  int read(uint8_t *, size_t, uint32_t wait_ms) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
    return 0;
  }
  void write(const uint8_t *f, size_t n) override {
    const uint32_t t0 = now();
    in_write = true;
    while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    last.assign(f, f + n);
    spans.emplace_back(t0, now());
    in_write = false;
    writes++;
  }
  uint32_t now() override {
    return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
  }
};

// Blocking adapter with real threads: a Stop from a second thread while the I/O task waits in run_step(2000), on an
// idle silent line and behind an unanswered read.
static void blocking_stop() {
  for (int behind_read = 0; behind_read < 2; behind_read++)
    for (uint32_t after = 0; after <= 10; after += 10) {
      if (!behind_read && after) continue;
      Silent port;
      Bus bus;
      Blocking b(bus, port);
      std::atomic<bool> quit{false};
      std::thread io([&] {
        while (!quit) b.run_step(2000);
      });
      Result rd;
      std::thread reader;
      if (behind_read) {
        reader = std::thread([&] { rd = b.read(CU, 4, 1, RO); });
        while (!port.writes.load()) std::this_thread::yield();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(behind_read ? after : 50));
      const uint32_t t0 = port.now();
      CHECK(b.send(STOP, RO) == nullptr);
      const uint32_t took = port.spans.back().second - t0;
      if (reader.joinable()) reader.join();
      quit = true;
      io.join();
      std::cout << "Blocking adapter, run_step(2000), Stop " << (behind_read ? "behind an unanswered read" : "on an idle line");
      if (behind_read) std::cout << " submitted " << after << " ms after it went out";
      std::cout << ": written after " << took << " ms real time\n";
      CHECK(took < (behind_read && !after ? 100u : 25u));  // right behind the read it also waits for the 20 ms gap
      CHECK(port.last == STOP && port.writes.load() == 1 + behind_read);
      if (behind_read) CHECK(rd.event == Result::FAILED && rd.error == INTERRUPTED);
    }
}

// The hook before the bus picks a frame: a Stop posted while the I/O task waits in read() goes out before an Open that
// was queued and waiting for a quiet line. Without the hook the Open would take that slot.
static void blocking_before_tx() {
  struct Busy : Port {
    uint32_t t = 1000;
    int busy = 10;  // reads that bring a byte: the line is not quiet
    bool *posted = nullptr;
    std::vector<Bytes> out;
    int read(uint8_t *b, size_t, uint32_t wait_ms) override {
      t += std::max<uint32_t>(wait_ms, 1);
      if (busy > 0) {
        busy--;
        b[0] = 0x55;
        return 1;
      }
      if (posted) *posted = true;  // the main loop posts a Stop during this read
      return 0;
    }
    void write(const uint8_t *f, size_t n) override { out.emplace_back(f, f + n); }
    uint32_t now() override { return t; }
  };
  for (int hook = 0; hook < 2; hook++) {
    Busy port;
    Bus bus;
    Blocking b(bus, port);
    bool posted = false;
    port.posted = &posted;
    Track open;
    bus.submit(Request::send(OPEN), ANY, open.cb(), port.t);
    std::function<void(uint32_t)> before_tx = [&](uint32_t now) {
      if (posted) bus.submit(Request::send(STOP), RO, nullptr, now);
      posted = false;
    };
    for (int i = 0; i < 100 && port.out.empty(); i++) b.run_step(Blocking::MAX_READ_MS, hook ? before_tx : std::function<void(uint32_t)>());
    CHECK(!port.out.empty() && port.out[0] == (hook ? STOP : OPEN));
    if (hook) CHECK(open.failed(DROPPED));
  }
}

// reset() while the I/O task is inside Port::write: it returns only after the write, nothing chosen before it goes out
// later, and the gap after the written frame still holds.
static void blocking_reset() {
  Silent port;
  port.hold = true;
  Bus bus;
  Blocking b(bus, port);
  std::atomic<bool> quit{false}, reset_done{false};
  std::thread io([&] {
    while (!quit) b.run_step(2000);
  });
  Result rd;
  std::thread reader([&] { rd = b.read(CU, 4, 1, RO); });
  while (!port.in_write) std::this_thread::yield();
  std::thread resetter([&] {
    b.reset();
    reset_done = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(!reset_done);
  port.hold = false;
  resetter.join();
  reader.join();
  CHECK(port.writes.load() == 1 && rd.event == Result::FAILED && rd.error == BUS_RESET);
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  CHECK(port.writes.load() == 1);  // the read's retries never went out
  CHECK(b.send(STOP, RO) == nullptr && port.writes.load() == 2);
  CHECK(port.spans[1].first - port.spans[0].second >= TX_GAP_MS);
  quit = true;
  io.join();
}

int main() {
  checks_twice();
  policies();
  stop_first();
  line_discipline();
  one_at_a_time();
  own_echo();
  reset_fails_all();
  reply_matching();
  late_pages();
  no_set_replay();
  reentrant();
  handoff_after_callbacks();
  no_replay_by_frame();
  stop_send_only();
  motion_purge();
  stalled_host();
  stop_echo();
  set_ack_run();
  echoed_pages();
  deadline_before_reply();
  deadlines();
  stop_latency();
  blocking_stop();
  blocking_reset();
  blocking_before_tx();
  std::cout << "test_transport: " << checks << " checks passed\n";
}
