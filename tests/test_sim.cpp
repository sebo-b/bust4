// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// sim: the made-up fixtures and the simulator's behaviour, then a long mixed run of the bus against it.
// Run: tests/run.sh
#include <algorithm>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include "bust4/proto/dep.h"
#include "bust4/proto/desc.h"
#include "bust4/proto/records.h"
#include "bust4/transport/bus.h"
#include "check.h"
#include "sim.h"

using namespace bust4;
using link::Bytes;
using link::make_frame;
using link::ME;
using link::View;
using sim::CU;
using sim::RX;

namespace {

// Talks to the simulator directly, without the transport.
struct Wire {
  sim::Sim s;
  uint32_t t = 1000;
  std::vector<Bytes> heard;
  explicit Wire(const sim::Fixture &f = sim::swing()) : s(f) { s.inject_truncated = false; }
  void send(link::Addr to, uint8_t proto, const Bytes &msg) {
    Bytes b{0};
    Bytes f = make_frame(to, ME, proto, msg);
    b.insert(b.end(), f.begin(), f.end());
    s.feed(b.data(), b.size(), t);
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
      s.tick(++t);
      Bytes f;
      while (s.poll(t, f)) heard.push_back(f);
    }
  }
  // The first DMP reply for dev/reg since the last call.
  bool reply(uint8_t dev, uint8_t reg, Bytes &msg) {
    run(100);
    for (auto &f : heard) {
      View v{f.data(), f.size()};
      if (proto::is_dmp(v) && proto::dev(v) == dev && proto::reg(v) == reg && !proto::is_request(v)) {
        msg.assign(v.msg(), v.msg() + v.msg_len());
        heard.clear();
        return true;
      }
    }
    heard.clear();
    return false;
  }
};

const sim::Reg *find(const sim::Fixture &f, uint8_t dev, uint8_t reg) {
  for (auto &r : f.regs)
    if (r.dev == dev && r.reg == reg) return &r;
  return nullptr;
}

}  // namespace

// Every fixture descriptor parses as spec 4.5 says, and has the shape its family needs.
static void fixtures() {
  for (const sim::Fixture *f : {&sim::swing(), &sim::sliding(), &sim::barrier()}) {
    for (auto &r : f->regs) {
      if (r.info.empty()) continue;
      proto::Desc d = proto::parse_desc(r.info.data(), r.info.size());
      // on purpose: an array with no index, a signed value; shown, never written
      if ((f == &sim::swing() && r.reg == 0x89) || (f == &sim::barrier() && r.reg == 0x8D)) {
        CHECK(d.ok && d.read_only && !(d.flags & 0x80));
        continue;
      }
      CHECK(d.ok && !d.read_only && d.kind != proto::Kind::RAW);
      CHECK(bool(d.flags & 0x80) == r.indexed);
      if (d.kind == proto::Kind::RANGE && r.can_get && !r.val0.empty() && d.size == r.val0.size())
        CHECK(!proto::validate(d, proto::be_value(r.val0.data(), r.val0.size())));
    }
    CHECK(f->menu.size() % 2 == 0);
  }
  auto desc = [](const sim::Fixture &f, uint8_t reg) {
    auto *r = find(f, 4, reg);
    return proto::parse_desc(r->info.data(), r->info.size());
  };
  const auto &sw = sim::swing();
  CHECK(desc(sw, 0x12).idx_count == 2 && desc(sw, 0x12).unit == 0x13 && desc(sw, 0x24).unit == 0x0B);
  CHECK(desc(sw, 0x8E).by_index() && !desc(sw, 0x61).by_index() && desc(sw, 0x0D).labels.size() == 2);
  CHECK(sw.menu.size() > 28);  // more than one page
  CHECK(desc(sim::sliding(), 0x11).type == 0x25 && !desc(sim::sliding(), 0x11).idx_count && find(sim::sliding(), 4, 0x10));
  CHECK(desc(sim::barrier(), 0x11).size == 1 && desc(sim::barrier(), 0x11).unit == 0x17);
}

static void registers() {
  Wire w;
  Bytes m;
  w.send(CU, link::DMP, proto::dmp_get(0, 0x09));
  CHECK(w.reply(0, 0x09, m) && std::string(m.begin() + 5, m.end()) == "SIM-SWING");
  w.send(RX, link::DMP, proto::dmp_get(0, 0x09));
  CHECK(w.reply(0, 0x09, m) && std::string(m.begin() + 5, m.end()) == "SIM-RX");
  // status codes, spec 4.3
  w.send(CU, link::DMP, proto::dmp_get(4, 0x77));
  CHECK(w.reply(4, 0x77, m) && m[4] == 0xFD);
  w.send(CU, link::DMP, proto::dmp_get(0x11, 0x80));
  CHECK(w.reply(0x11, 0x80, m) && m[4] == 0xFE);
  w.send(CU, link::DMP, proto::dmp_get_index(4, 0x24, 2));
  CHECK(w.reply(4, 0x24, m) && m[4] == 0xF1);
  w.send(CU, link::DMP, proto::dmp_set_index(4, 0x24, 2, {5}));
  CHECK(w.reply(4, 0x24, m) && m[4] == 0xF2);
  w.send(CU, link::DMP, proto::dmp_set(4, 0x03, {1}));
  CHECK(w.reply(4, 0x03, m) && m[4] == 0xF2);
  w.send(CU, link::DMP, proto::dmp_info(4, 0x01));
  CHECK(w.reply(4, 0x01, m) && m[2] == 0x09 && m[4] == 0xF0);
  w.send(RX, link::DMP, proto::dmp_info(0x0A, 0x50));
  CHECK(w.reply(0x0A, 0x50, m) && m[4] == 0x00 && m.size() == 5);
  w.send(RX, link::DMP, proto::dmp_get(0x0A, 0x50));
  CHECK(w.reply(0x0A, 0x50, m) && m[4] == 0xFD);
  // indexed form, spec 4.4
  w.send(CU, link::DMP, proto::dmp_get_index(4, 0x12, 1));
  CHECK(w.reply(4, 0x12, m) && m == (Bytes{4, 0x12, 0x19, 3, 0, 1, 0x03, 0x70}));
  w.send(CU, link::DMP, proto::dmp_set_index(4, 0x24, 1, {0x14}));
  CHECK(w.reply(4, 0x24, m) && m[2] == 0x29 && m[4] == 0 && w.s.value(4, 0x24, 1) == Bytes{0x14});
  // paged menu, spec 4.6
  w.send(CU, link::DMP, proto::dmp_get(0, 0x10, 0, {4}));
  CHECK(w.reply(0, 0x10, m) && m[2] == 0x18 && m[3] == 28 && m.size() == 5 + 28);
  w.send(CU, link::DMP, proto::dmp_get(0, 0x10, 28, {4}));
  CHECK(w.reply(0, 0x10, m) && m[2] == 0x19 && m[3] == sim::swing().menu.size());
  // an offset past the end: an empty final page
  w.send(CU, link::DMP, proto::dmp_get(0, 0x10, 200, {4}));
  CHECK(w.reply(0, 0x10, m) && m == (Bytes{0, 0x10, 0x19, 200, 0}));
  w.send(CU, link::DMP, proto::dmp_get(0, 0x09, 50));
  CHECK(w.reply(0, 0x09, m) && m == (Bytes{0, 0x09, 0x19, 50, 0}));
  // the floor's counters
  w.send(CU, link::DMP, proto::dmp_set(0, 0xF0, {1}));
  w.send(CU, link::DMP, proto::dmp_set(4, 0x0C, {0}));
  w.run(100);
  CHECK(w.s.bootloader_hits == 1 && w.s.delete_hits == 1);
}

static void receiver() {
  Wire w;
  Bytes m;
  CHECK(w.s.slots_used() == 1);
  // first free slot, spec 6.3
  proto::Remote r;
  r.serial = 0x123456;
  r.key = 2;
  r.counter = 7;
  Bytes rec = proto::make_record(r);
  Bytes msg{0xFF, 0xFF};
  msg.insert(msg.end(), rec.begin(), rec.end());
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x25, msg));
  CHECK(w.reply(0x0A, 0x25, m) && m[2] == 0x39 && m[4] == 0 && w.s.slots_used() == 2 && !memcmp(w.s.slot(1), rec.data(), 8));
  r.key = 4;
  rec = proto::make_record(r);
  std::copy(rec.begin(), rec.end(), msg.begin() + 2);
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x25, msg));
  CHECK(w.reply(0x0A, 0x25, m) && w.s.slots_used() == 3);
  // a Mode I record of the same remote reuses its first slot and zeroes the others
  r.key = 0;
  rec = proto::make_record(r);
  std::copy(rec.begin(), rec.end(), msg.begin() + 2);
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x25, msg));
  CHECK(w.reply(0x0A, 0x25, m) && w.s.slots_used() == 2 && !memcmp(w.s.slot(1), rec.data(), 8));
  CHECK(proto::slot_empty(w.s.slot(2), 8) && w.s.slot(2)[0] == 0);
  w.send(RX, link::DMP, proto::dmp_get(0x0A, 0x25, 0, {0, 1}));
  CHECK(w.reply(0x0A, 0x25, m) && m[2] == 0x01 && m[3] == 10 && !memcmp(&m[7], rec.data(), 8));
  // a receiver's SET is done with 39 (spec 4.2), learn mode's with 29 (spec 6.4, below)
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x40, {0xFF, 0xFD}));
  CHECK(w.reply(0x0A, 0x40, m) && m[2] == 0x39 && m[4] == 0);
  // the simulated control unit's own state events reach the simulated receiver too
  w.s.rx_heard_state = -1;
  w.send(CU, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x03));
  w.run(2000);
  CHECK(w.s.rx_heard_state == 2);
  w.send(CU, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x02));
  w.run(2000);
  w.heard.clear();
  // learn mode, spec 6.4: an unstored remote is reported about three times, 0.7 s apart
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x26, {0x64}));
  CHECK(w.reply(0x0A, 0x26, m) && m[2] == 0x29 && w.s.learning());
  w.run(6000);
  int reports = 0;
  for (auto &f : w.heard) {
    proto::LearnReport lr;
    View v{f.data(), f.size()};
    if (proto::parse_learn(v, lr)) {
      reports++;
      CHECK(lr.serial == w.s.learn_serial && lr.key == 2 && v.to() == ME);
    }
  }
  CHECK(reports == 3);
  w.send(RX, link::DMP, proto::dmp_set(0x0A, 0x26, {0}));
  CHECK(w.reply(0x0A, 0x26, m) && !w.s.learning());
}

// The unbound receiver's search (spec 6.10): GET 04/00 to everyone every 10.5 s; an answer binds it, once.
static void receiver_search() {
  Wire w;
  w.s.rx_search = true;
  w.s.cu_present = false;
  w.run(10600);
  CHECK(w.heard.size() == 1 && link::hex(w.heard[0]) == "55 0D FF FF 00 0A 08 06 04 04 00 99 00 00 9D 0D" && !w.s.rx_bound());
  w.heard.clear();
  w.send(link::BROADCAST, link::DEP, {0x04, 0x02, 0x05, 0, 0, 0});  // a state event restarts the period
  w.run(10000);
  CHECK(w.heard.empty() && w.s.rx_heard_state == 5);
  w.run(600);
  CHECK(w.heard.size() == 1);
  w.heard.clear();
  w.send(RX, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, 0x03});
  w.run(30000);
  CHECK(w.s.rx_bound() && w.heard.size() == 1 && proto::status(View{w.heard[0].data(), w.heard[0].size()}) == 0x01);
  // with the simulated control unit there, its answer binds the receiver at the first search
  Wire c;
  c.s.rx_search = true;
  c.run(10600);
  CHECK(c.s.rx_bound() && c.heard.size() == 3);
  // a state event to FF 01 restarts the period too: state events are not filtered on TO (spec 3.4, 9.6)
  Wire f;
  f.s.rx_search = true;
  f.s.cu_present = false;
  f.run(5000);
  f.send({0xFF, 0x01}, link::DEP, {0x04, 0x02, 0x04, 0, 0, 0});
  f.run(10000);
  CHECK(f.heard.empty() && f.s.rx_heard_state == 4);
}

static void motion() {
  for (const sim::Fixture *fx : {&sim::swing(), &sim::sliding(), &sim::barrier()}) {
    Wire w(*fx);
    w.send(CU, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x03));
    w.run(7000);
    int moves = 0;
    bool by_command = false, open = false;
    for (auto &f : w.heard) {
      View v{f.data(), f.size()};
      proto::StateEvent e;
      proto::MovementEvent mv;
      if (proto::parse_state_event(v, e)) {
        by_command |= e.state == 131 && e.cause == 25 && v.to() == ME;
        open |= e.state == 4;
      }
      if (proto::parse_movement_event(v, mv)) moves += mv.state == 2;
    }
    CHECK(by_command && open && moves >= 10 && w.s.state() == 4);
    auto *mx = find(*fx, 4, 0x12);
    CHECK(w.s.value(4, 0x11) == mx->val0);
    w.heard.clear();
    w.s.press_key(1, w.t);  // Mode I key: step-by-step, so it closes
    w.run(100);
    CHECK(w.s.state() == 3);
    w.send(CU, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x02));
    w.run(100);
    CHECK(w.s.state() == 1);
  }
}

// Thousands of mixed requests through the bus, random reply delays, truncated replies on, single-wire echo, and some
// replies held back past the reply window so they turn up late, during other requests.
static void long_run() {
  using namespace transport;
  struct Any : Policy {
    const char *check(const uint8_t *, size_t) const override { return nullptr; }
  } any;
  sim::Sim s;
  s.reply_max = 120;  // wider than the default backoff, still inside the reply window
  Bus bus;
  uint32_t t = 1000, rnd = 777;
  auto rand = [&](uint32_t n) {
    rnd = rnd * 1103515245 + 12345;
    return (rnd >> 16) % n;
  };
  uint32_t taps_bad = 0, sent_events = 0;
  bus.set_tap([&](char dir, const uint8_t *, size_t, uint32_t) { taps_bad += dir == '!'; });
  auto deliver = [&](const Bytes &f) {
    Bytes b{0};
    b.insert(b.end(), f.begin(), f.end());
    bus.feed(b.data(), b.size(), t);
  };

  struct Pending {
    std::function<bool(const Result &)> ok;  // checked against the simulator when the request is DONE
    bool absent = false;
    std::string key;  // what a reply answers: dev, reg, and the slot or index
    int queued = 0, sent = 0, finals = 0;
  };
  std::map<Ticket, Pending> pend;
  std::map<std::string, int> failures;
  int submitted = 0, done = 0, mismatches = 0, finished = 0;
  const uint8_t plain[] = {0x80, 0x81, 0x31, 0x03, 0x0D, 0x8E, 0x61, 0x51};
  const uint8_t indexed[] = {0x12, 0x1B, 0x24, 0x25, 0x2A};
  const Bytes menu = sim::swing().menu;
  // Late replies: while one is held, nothing that it could answer is submitted, so accepting it would be a mismatch.
  struct Held {
    uint32_t due;
    Bytes f;
    std::string key;
  };
  std::vector<Held> held;
  int late = 0;
  auto blocked = [&](const std::string &k) {
    return !k.empty() && std::any_of(held.begin(), held.end(), [&](const Held &h) { return h.key == k; });
  };
  auto reply_key = [&](const Bytes &f) -> std::string {
    View v{f.data(), f.size()};
    const uint8_t d = proto::dev(v), r = proto::reg(v);
    std::string k{char(d), char(r)};
    if (d == 0x0A && r == 0x25 && proto::data_len(v) >= 2) k += std::string{char(proto::data(v)[0]), char(proto::data(v)[1])};
    if (d == 4 && std::count(indexed, indexed + sizeof indexed, r) && (proto::op(v) & proto::F_GET) && proto::data_len(v))
      k += char(proto::data(v)[0]);
    return k;
  };

  auto submit = [&]() {
    Request r;
    Pending p;
    uint32_t kind;
    do {
      kind = rand(100);
      p = Pending{};
      if (kind < 25) {
        const uint8_t reg = plain[rand(sizeof plain)];
        r = Request::read(CU, 4, reg);
        p.key = {4, char(reg)};
        p.ok = [&s, reg](const Result &x) { return x.status == 0 && x.value == s.value(4, reg); };
      } else if (kind < 40) {
        const uint8_t reg = indexed[rand(sizeof indexed)], idx = uint8_t(rand(2));
        r = Request::read_index(CU, 4, reg, idx);
        p.key = {4, char(reg), char(idx)};
        p.ok = [&s, reg, idx](const Result &x) {
          Bytes want{idx};
          Bytes v = s.value(4, reg, idx);
          want.insert(want.end(), v.begin(), v.end());
          return x.status == 0 && x.value == want;
        };
      } else if (kind < 47) {
        const uint8_t reg = plain[rand(sizeof plain)];
        r = Request::read(CU, 4, reg, proto::OP_INFO);
        p.key = {4, char(reg)};
        p.ok = [reg](const Result &x) {
          for (auto &e : sim::swing().regs)
            if (e.dev == 4 && e.reg == reg) return x.status == 0 && x.value == e.info;
          return false;
        };
      } else if (kind < 52) {
        r = Request::read(CU, 0, 0x10, proto::OP_GET, {4});
        p.key = {0, 0x10};
        p.ok = [menu](const Result &x) { return x.status == 0 && x.value == menu; };
      } else if (kind < 65) {
        const uint8_t n = uint8_t(rand(16));
        r = Request::read(RX, 0x0A, 0x25, proto::OP_GET, {0, n}, 2);
        p.key = {0x0A, 0x25, 0, char(n)};
        p.ok = [&s, n](const Result &x) {
          Bytes want{0, n};
          want.insert(want.end(), s.slot(n), s.slot(n) + sim::REC);
          return x.status == 0 && x.value == want;
        };
      } else if (kind < 75) {
        const uint8_t reg = rand(2) ? 0x80 : 0x81, v = uint8_t(reg == 0x80 ? rand(2) : rand(251));
        r = Request::write(CU, 4, reg, {v});
        p.key = {4, char(reg)};
        p.ok = [&s, reg, v](const Result &x) { return x.status == 0 && s.value(4, reg) == Bytes{v}; };
      } else if (kind < 82) {
        const uint8_t reg = indexed[1 + rand(3)], idx = uint8_t(rand(2)), v = uint8_t(rand(51));
        r = Request::write(CU, 4, reg, {idx, v});
        p.key = {4, char(reg), char(idx)};
        p.ok = [&s, reg, idx, v](const Result &x) { return x.status == 0 && s.value(4, reg, idx) == Bytes{v}; };
      } else if (kind < 90) {
        const uint8_t n = uint8_t(1 + rand(15));
        Bytes rec(sim::REC);
        for (auto &b : rec) b = uint8_t(rand(256));
        rec[0] = uint8_t(n);  // never all FF or all 00
        Bytes msg{0, n};
        msg.insert(msg.end(), rec.begin(), rec.end());
        r = Request::write(RX, 0x0A, 0x25, msg);
        p.key = {0x0A, 0x25, 0, char(n)};
        p.ok = [&s, n, rec](const Result &x) { return x.status == 0 && !memcmp(s.slot(n), rec.data(), sim::REC); };
      } else if (kind < 96) {
        r = Request::read({0x00, 0x0B}, 4, 1);  // nobody there
        p.absent = true;
      } else {
        const uint8_t cmd = rand(3) == 0 ? 0x02 : rand(2) ? 0x03 : 0x04;
        r = Request::send(make_frame(CU, ME, link::DEP, proto::run_command(proto::SENDER_TOOL, cmd)));
        p.ok = [](const Result &) { return true; };
      }
    } while (blocked(p.key));
    Ticket id = bus.submit(
        std::move(r), any,
        [&](const Result &x) {
          Pending &q = pend[x.ticket];
          if (x.event == Result::QUEUED) q.queued++;
          if (x.event == Result::SENT) {
            q.sent++;
            sent_events++;
          }
          if (x.event == Result::DONE || x.event == Result::FAILED) {
            q.finals++;
            finished++;
            if (x.event == Result::DONE) {
              done++;
              if (q.absent || !q.ok(x)) mismatches++;
            } else {
              failures[x.error]++;
              if (x.error == NO_REPLY && !q.absent) mismatches++;  // a present node always answers in time here
            }
          }
        },
        t);
    CHECK(id);
    Pending &q = pend[id];
    q.ok = p.ok;
    q.absent = p.absent;
    q.key = p.key;
    submitted++;
  };

  // A frame takes about 1 ms per byte at 9600 baud; the simulator hears it, and we hear it back, once it has left.
  const int N = 4000;
  Bytes tx;
  uint32_t tx_end = 0;
  bool in_tx = false;
  const uint32_t t_start = t;
  while ((submitted < N || finished < submitted || !held.empty()) && t - t_start < 3600000) {
    t++;
    s.tick(t);
    Bytes f;
    while (s.poll(t, f)) {
      View v{f.data(), f.size()};
      // A good GET or INFO reply, now and then, unless one for the same thing is held already or two requests could
      // take it.
      if (link::frame_ok(f.data(), f.size()) && proto::is_dmp(v) && !proto::is_request(v) && !proto::status(v) &&
          !(proto::op(v) & (proto::F_SET | proto::F_EVT)) && rand(100) < 4) {
        const std::string k = reply_key(f);
        const auto open = std::count_if(pend.begin(), pend.end(), [&](auto &e) { return !e.second.finals && e.second.key == k; });
        if (!blocked(k) && open <= 1) {
          held.push_back({t + 520 + rand(400), f, k});
          continue;
        }
      }
      deliver(f);
    }
    for (auto it = held.begin(); it != held.end();) {
      if (int32_t(t - it->due) < 0) {
        ++it;
        continue;
      }
      deliver(it->f);
      late++;
      it = held.erase(it);
    }
    if (in_tx && t >= tx_end) {
      in_tx = false;
      bus.sent(t);
      deliver(tx);  // single-wire echo
      Bytes b{0};
      b.insert(b.end(), tx.begin(), tx.end());
      s.feed(b.data(), b.size(), t);
    }
    bus.tick(t);
    while (submitted < N && submitted - finished < 3) submit();
    if (!in_tx && bus.poll_tx(t, tx)) {
      in_tx = true;
      tx_end = t + uint32_t(tx.size()) + 1;
    }
  }
  const auto c = bus.counters();
  int lost = 0, disorder = 0;
  for (auto &[id, q] : pend) {
    lost += q.finals != 1;
    disorder += q.queued != 1;
  }
  std::cout << "Long simulator run: " << submitted << " requests in " << (t - t_start) / 1000 << " virtual s, " << done
            << " done, " << mismatches << " mismatches";
  for (auto &[why, n] : failures) std::cout << ", " << n << " failed \"" << why << "\"";
  std::cout << "; counters rx " << c.rx << " tx " << c.tx << " echo " << c.echo << " bad " << c.bad << " timeouts "
            << c.timeouts << " busy " << c.busy << "; " << s.truncated << " truncated replies injected, " << late << " replies delivered late\n";
  CHECK(submitted == N && finished == N && lost == 0 && disorder == 0 && mismatches == 0);
  CHECK(int(pend.size()) == N);
  CHECK(c.tx == sent_events && c.echo == c.tx && c.rx == s.frames_out && c.bad == taps_bad && c.busy == 0);
  CHECK(s.truncated > 0 && c.bad >= s.truncated);
  for (auto &[why, n] : failures)  // nobody there, or a Stop took the bus or dropped a queued command
    CHECK(why == std::string(NO_REPLY) || why == std::string(INTERRUPTED) || why == std::string(DROPPED));
  // each absent read tried three times; each held reply cost its request at most one more
  CHECK(failures[NO_REPLY] > 0 && c.timeouts >= uint32_t(3 * failures[NO_REPLY]) &&
        c.timeouts <= uint32_t(3 * failures[NO_REPLY] + late) && late > 50);
  CHECK(s.bootloader_hits == 0 && s.delete_hits == 0);
}

int main() {
  fixtures();
  registers();
  receiver();
  receiver_search();
  motion();
  long_run();
  std::cout << "test_sim: " << checks << " checks passed\n";
}
