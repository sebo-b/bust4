// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// console: the Gate Console service against the simulator on a fake clock: service mode and its end, the gate on every
// write class, raw send and its floor, the Stop path and a Stop flood, the frame cursor, codes in every error, and the
// HTTP side's decisions (intake.h). Run: tests/run.sh
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <vector>
#include "bust4/console/button.h"
#include "bust4/console/console.h"
#include "bust4/console/intake.h"
#include "bust4/console/settings.h"
#include "bust4/proto/dmp.h"
#include "bust4/proto/safety.h"
#include "check.h"
#include "sim.h"

using namespace bust4;
using console::Console;
using console::Request;
using console::Response;
using link::Bytes;

// Live heap blocks, to see that a flood of requests leaves nothing behind
static long live_blocks = 0;
void *operator new(size_t n) {
  if (void *p = malloc(n ? n : 1)) {
    live_blocks++;
    return p;
  }
  throw std::bad_alloc();
}
void operator delete(void *p) noexcept {
  if (p) {
    live_blocks--;
    free(p);
  }
}
void operator delete(void *p, size_t) noexcept { operator delete(p); }

namespace {

struct Hub : console::Hub {
  transport::Bus wire;
  bool cu_role{false}, open{true};
  bool has_cu{false};
  link::Addr cu{};  // the control unit the host found, with has_cu
  roles::OxiClient *own{nullptr};  // the host's own receiver client
  roles::CuClient *own_cu{nullptr};  // the host's own control-unit client
  uint32_t gen{0};
  int statuses{0}, positions{0};
  std::vector<std::tuple<uint8_t, int, Bytes>> values;  // register, index, value the console handed over
  int lists{0}, words{0}, changed{0}, settings{0};  // what the console handed over: lists, words, memory writes, erases
  size_t last_rows{0};
  int last_word{-1};
  explicit Hub(link::Addr me = link::ME) : wire(me) {}
  bool receiver_busy() const override { return own && !own->idle(); }
  bool cu_busy() const override { return own_cu && !own_cu->idle(); }
  uint32_t cu_generation() const override { return gen; }
  void cu_status(link::Addr, const roles::Status &) override { statuses++; }
  void cu_value(link::Addr, uint8_t, uint8_t reg, int index, const Bytes &v) override { values.emplace_back(reg, index, v); }
  void cu_position(link::Addr, const proto::Desc &, size_t, const roles::Position &) override { positions++; }
  std::string remote_function(const proto::Remote &r) const override { return r.cmd ? "" : "whole remote"; }
  void remotes_read(const std::vector<console::Stored> &rows) override {
    lists++;
    last_rows = rows.size();
  }
  void receiver_changed() override { changed++; }
  void receiver_settings_changed() override { settings++; }
  void receiver_word(uint16_t w) override {
    words++;
    last_word = w;
  }
  bool control_unit_role() const override { return cu_role; }
  bool control_unit(link::Addr &a) const override {
    a = cu;
    return has_cu;
  }
  bool may_transmit() const override { return open; }
  link::Addr receiver() const override { return sim::RX; }

 private:
  transport::Bus &bus() override { return wire; }
};

// The bus with the simulator on the far side, the console tapping it and stepping before each frame is picked.
struct Rig {
  sim::Sim s;
  Hub hub;
  std::unique_ptr<Console> con;
  uint32_t t = 1000;
  std::vector<Bytes> sent;
  explicit Rig(console::Options o = {}, bool raw = false, const sim::Fixture &fx = sim::swing(),
               const sim::Fixture &rx = sim::receiver())
      : s(fx, rx) {
    s.inject_truncated = false;
    con = std::make_unique<Console>(hub, o);
    if (raw) con->enable_raw();
    hub.wire.set_tap([this](char d, const uint8_t *f, size_t n, uint32_t now) { con->tap(d, f, n, now); });
  }
  void deliver(const Bytes &f) {
    Bytes b{0};
    b.insert(b.end(), f.begin(), f.end());
    hub.wire.feed(b.data(), b.size(), t);
  }
  void step() {
    t++;
    s.tick(t);
    Bytes f;
    while (s.poll(t, f)) deliver(f);
    hub.wire.tick(t);
    con->step(t);
    if (hub.wire.poll_tx(t, f)) {
      sent.push_back(f);
      hub.wire.sent(t);
      deliver(f);
      Bytes b{0};
      b.insert(b.end(), f.begin(), f.end());
      s.feed(b.data(), b.size(), t);
    }
  }
  void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) step();
  }
  // The request's response, stepping the bus until it comes (at most max_ms).
  Response call(bool post, const char *path, const std::string &query = "", uint32_t max_ms = 5000) {
    Request r;
    r.post = post;
    r.path = path;
    // "a=1|psk=x": after '|' the form body (the secrets, and arguments too)
    const size_t bar = query.find('|');
    r.parse_query(query.substr(0, bar));
    if (bar != std::string::npos) r.parse_form(query.substr(bar + 1));
    auto got = std::make_shared<std::unique_ptr<Response>>();
    con->handle(r, [got](Response x) { *got = std::make_unique<Response>(std::move(x)); }, t);
    for (uint32_t i = 0; i < max_ms && !*got; i++) step();
    CHECK(*got);
    return **got;
  }
};

bool has(const Response &r, const std::string &s) { return r.body.find(s) != std::string::npos; }
// Frames we sent of this register and op
int sent(const Rig &g, uint8_t d, uint8_t reg, uint8_t op) {
  return int(std::count_if(g.sent.begin(), g.sent.end(), [&](const Bytes &f) {
    const link::View v{f.data(), f.size()};
    return proto::is_dmp(v) && proto::dev(v) == d && proto::reg(v) == reg && proto::op(v) == op;
  }));
}
// The job's end: GET remotes until it no longer runs
Response job_end(Rig &g, uint32_t max_ms = 60000) {
  Response r;
  for (uint32_t t = 0; t < max_ms; t += 100) {
    r = g.call(false, "remotes");
    if (!has(r, "\"running\":true")) return r;
    g.run(100);
  }
  CHECK(!"the job ended");
  return r;
}
bool code(const Response &r, const char *c) { return has(r, std::string("\"code\":\"") + c + "\""); }

Bytes frame(link::Addr to, uint8_t proto, const Bytes &msg) { return link::make_frame(to, link::ME, proto, msg); }
const char *needs(const Bytes &f) { return console::Service::needs(f.data(), f.size()); }

void query() {
  Request r;
  r.parse_query("hex=FFFF+5090%2008&n=5&flag&x=%zz");
  CHECK(r.arg("hex") == "FFFF 5090 08" && r.arg("n") == "5" && r.has("flag") && r.arg("flag").empty());
  CHECK(r.arg("x") == "%zz" && !r.has("y") && r.arg("y").empty());
  // a form body, decoded; an ordinary argument from the query first, else from the body; secrets: the query only
  r.parse_form("psk=a%26b&ssid=Home&value2=7&n=9");
  CHECK(r.form == (std::vector<std::pair<std::string, std::string>>{{"psk", "a&b"}, {"ssid", "Home"}, {"value2", "7"}, {"n", "9"}}));
  CHECK(r.arg("n") == "5" && r.arg("ssid") == "Home" && r.has("ssid") && !r.in_query("ssid") && r.in_query("n"));
  CHECK(r.arg("psk") == "a&b" && !r.in_query("psk") && !r.has("nope"));
}

// Decision 9: what a remote or a push button at the unit could do is free, everything else needs service mode.
void service_classes() {
  const link::Addr cu = sim::CU, rx = sim::RX;
  CHECK(!needs(frame(cu, link::DEP, {0x01, 0x82, 0x02, 0x64})));  // Stop
  for (int c = 0; c < 0x100; c++) {
    const bool free = c <= 0x07 || (c >= 0x0B && c <= 0x1A);  // spec 3.2
    CHECK(!needs(frame(cu, link::DEP, {0x01, 0x82, uint8_t(c), 0x64})) == free);
  }
  CHECK(needs(frame(cu, link::DEP, {0x0A, 0x82, 0x03, 0x64})));  // another sender class
  CHECK(needs(frame(cu, link::DEP, {0x01, 0x82, 0x03})));        // not the run command's shape
  CHECK(needs(frame(cu, link::DEP, {0x01, 0xC1, 0x01, 0x64})));  // hold-to-run, spec 3.3
  CHECK(needs(frame(cu, link::DEP, {0x0A, 0x81, 0x01, 0x80})));  // a key frame, spec 3.6
  CHECK(needs(frame(link::BROADCAST, link::DEP, {0x04, 0x02, 0x01, 0x00, 0x00, 0x00})));  // a state event, spec 3.4
  CHECK(!needs(frame(cu, link::DMP, proto::dmp_get(0x04, 0x01))));
  CHECK(!needs(frame(cu, link::DMP, proto::dmp_info(0x04, 0x24))));
  CHECK(needs(frame(cu, link::DMP, proto::dmp_set(0x04, 0x5B, {0x3C}))));
  // remote management: memory, learn mode, flags, PIN (spec 6.3-6.6)
  for (uint8_t reg : {0x25, 0x26, 0x40, 0x10}) CHECK(needs(frame(rx, link::DMP, proto::dmp_set(0x0A, reg, {0x64}))));
  for (uint8_t reg : {0x25, 0x40, 0x10}) CHECK(needs(frame(rx, link::DMP, proto::dmp_set(0x0A, reg, {0x00}))));
  // learn mode off is free, so a session service mode no longer covers can end (spec 6.4); only that exact SET
  CHECK(!needs(frame(rx, link::DMP, proto::dmp_set(0x0A, 0x26, {0x00}))));
  CHECK(needs(frame(rx, link::DMP, proto::dmp_set(0x0A, 0x26, {0x00, 0x00}))));
  CHECK(needs(frame(rx, link::DMP, proto::dmp_set(0x04, 0x26, {0x00}))));
  // A GET of a trigger, a delete or a secret is not a read; its descriptor is (spec 5.2, 6.5, 9.1)
  const std::pair<uint8_t, uint8_t> unread[] = {{0x04, 0x0A}, {0x04, 0x0B}, {0x04, 0x0C}, {0x0A, 0x20}, {0x04, 0xB4}, {0x0A, 0x10}};
  for (const auto &[d, reg] : unread) {
    CHECK(needs(frame(cu, link::DMP, proto::dmp_get(d, reg))));
    CHECK(!needs(frame(cu, link::DMP, proto::dmp_info(d, reg))));
  }
  Bytes reply = link::make_frame(link::ME, cu, link::DMP, {0x04, 0x01, 0x19, 0x01, 0x00, 0x05});
  CHECK(needs(reply));  // not a request
  Bytes bad = frame(cu, link::DMP, proto::dmp_get(0x04, 0x01));
  bad[bad.size() - 2] ^= 1;
  CHECK(needs(bad));  // invalid: fail closed
}

void service_mode_ends() {
  console::Options o;
  o.service_ms = 60000;
  Rig g(o, true);
  CHECK(code(g.call(false, "service"), "off"));
  CHECK(code(g.call(true, "service", "on=1"), "confirm"));
  CHECK(code(g.call(true, "service", "on=yes&confirm=1"), "args"));
  const uint32_t on_at = g.t;
  Response r = g.call(true, "service", "on=1&confirm=1");
  CHECK(code(r, "on") && has(r, "\"left_s\":60") && has(r, "\"timeout_s\":60"));
  // Polling, refused requests and free frames through the gate do not keep it on
  for (int i = 0; i < 50; i++) {
    g.run(1000);
    g.call(false, "info");
    g.call(false, "frames");
    g.call(false, "nope");
  }
  CHECK(code(g.call(true, "nodes"), "scanned"));
  CHECK(code(g.call(false, "service"), "on"));
  g.run(60000 - (g.t - on_at));
  CHECK(code(g.call(false, "service"), "off"));
  // A frame that needs it does
  g.call(true, "service", "on=1&confirm=1");
  g.run(59000);
  CHECK(code(g.call(true, "raw", "hex=0003 5090 08 045BA900013C"), "sent"));
  g.run(59000);
  CHECK(code(g.call(false, "service"), "on"));
  g.run(1500);
  CHECK(code(g.call(false, "service"), "off"));  // over, and a request does not bring it back
  CHECK(code(g.call(false, "service"), "off"));
  // Only once it went out: one that passed the gate when queued and was refused when handed out does not
  g.call(true, "service", "on=1&confirm=1");
  g.run(59000);
  std::vector<Response> got;
  Request scan, set;
  scan.post = set.post = true;
  scan.path = "nodes";
  set.path = "raw";
  set.parse_query("hex=0003 5090 08 045BA900013C&wait_ms=0");
  g.con->handle(scan, [&](Response x) { got.push_back(x); }, g.t);
  g.run(5);  // the WHO is out, its answers awaited
  g.con->handle(set, [&](Response x) { got.push_back(x); }, g.t);  // passes the gate, waits behind the scan
  g.hub.open = false;
  g.run(1100);
  g.hub.open = true;
  CHECK(got.size() == 2 && code(got[1], "bus_closed") && code(g.call(false, "service"), "off"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "service", "on=0"), "off"));
  // Its end is final even when the clock comes round again into its window (step() saw it end)
  g.call(true, "service", "on=1&confirm=1");
  g.run(61000);
  g.t += 0xFFFFFFFFu - 59999;
  CHECK(code(g.call(false, "service"), "off"));
}

// The console's gate in front of every frame: closed bus, service mode where needs() says so, then the inner policy.
void gate() {
  Rig g;
  console::Service svc(1000);
  const transport::AllowList allow({0x03}, {{0x04, 0x5B}});
  console::Gate gate(allow, svc, g.hub);
  const Bytes get = frame(sim::CU, link::DMP, proto::dmp_get(0x04, 0x01));
  const Bytes set = frame(sim::CU, link::DMP, proto::dmp_set(0x04, 0x5B, {0x3C}));
  const Bytes open = frame(sim::CU, link::DEP, {0x01, 0x82, 0x03, 0x64});
  const Bytes photo = frame(sim::CU, link::DEP, {0x01, 0x82, 0x1B, 0x64});
  CHECK(!gate.check(get.data(), get.size()) && !gate.check(open.data(), open.size()));
  CHECK(gate.check(set.data(), set.size()) == console::SERVICE_OFF);
  CHECK(gate.check(photo.data(), photo.size()) == console::SERVICE_OFF);
  svc.set(true, g.hub.wire.now());
  CHECK(!gate.check(set.data(), set.size()));
  CHECK(gate.check(photo.data(), photo.size()) && gate.check(photo.data(), photo.size()) != console::SERVICE_OFF);
  CHECK(!gate.lifts_protected());
  g.hub.open = false;
  CHECK(gate.check(get.data(), get.size()) == console::BUS_CLOSED);
  // raw: every frame needs service mode
  console::Service off(1000);
  const transport::ReadOnly ro;
  console::Gate raw(ro, off, g.hub, true);
  g.hub.open = true;
  CHECK(raw.check(get.data(), get.size()) == console::SERVICE_OFF && raw.lifts_protected());
}

void raw_send() {
  {
    Rig g;  // raw_send off: the endpoint is not there
    g.call(true, "service", "on=1&confirm=1");
    CHECK(code(g.call(true, "raw", "hex=0003 5090 08 0401990000"), "raw_off"));
  }
  Rig g({}, true);
  CHECK(code(g.call(true, "raw", "hex=0003 5090 08 0401990000"), "service_off"));
  CHECK(g.sent.empty());
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "raw", "hex=zz"), "hex"));
  CHECK(code(g.call(true, "raw", "hex=0003"), "hex"));
  CHECK(code(g.call(true, "raw", "hex=0003 5090 08 0401990000&wait_ms=1001"), "args"));
  Response r = g.call(true, "raw", "hex=0003 5090 08 0401990000");
  CHECK(code(r, "sent") && has(r, "\"timeout\":false") && has(r, "\"replies\":[{\"hex\":\"55"));
  r = g.call(true, "raw", "hex=FFFF 5090 08 0004990000&collect=1&wait_ms=800");
  CHECK(code(r, "sent") && has(r, "},{\"hex\""));  // both nodes answered
  r = g.call(true, "raw", "|hex=0003 5090 08 0401990000&wait_ms=300");  // the frame in the form body
  CHECK(code(r, "sent") && has(r, "\"replies\":[{\"hex\":\"55"));
  r = g.call(true, "raw", "hex=0003 5090 08 04EE990000&wait_ms=0");
  CHECK(code(r, "sent") && has(r, "\"timeout\":false"));
  // raw is raw: a key's bytes as received, its value never decoded (spec 6.5)
  r = g.call(true, "raw", "hex=000A 5090 08 0A33990000");
  CHECK(code(r, "sent") && has(r, "19 02 00 6B 2E") && has(r, "Distributor key: (hidden)") && !has(r, "27438"));
  // the floor's absolute class stays, raw or not; the protected class is lifted only here (spec 9.1)
  const size_t before = g.sent.size();
  CHECK(code(g.call(true, "raw", "hex=FFFF 5090 08 00F0A900 0100"), "never_send"));
  CHECK(code(g.call(true, "raw", "hex=F0 04 FF FF 02 00"), "never_send"));
  CHECK(code(g.call(true, "raw", "hex=55 0D 00 03 50 90 08 06 CD 04 01 99 00 00 9C 0E"), "never_send"));  // checksum
  CHECK(g.sent.size() == before);
  r = g.call(true, "raw", "hex=0003 5090 08 0413A9000101&wait_ms=0");
  CHECK(code(r, "sent") && g.sent.size() == before + 1 && g.sent.back()[10] == 0x13);
  // service mode off while a SET waits behind a long exchange: refused when the bus hands it out
  Request slow;
  slow.post = true;
  slow.path = "raw";
  slow.parse_query("hex=FFFF 5090 08 0004990000&collect=1&wait_ms=1000");
  Request set = slow;
  set.parse_query("hex=0003 5090 08 045BA900013C&wait_ms=300");
  std::vector<Response> got;
  g.con->handle(slow, [&](Response x) { got.push_back(x); }, g.t);
  g.run(30);
  g.con->handle(set, [&](Response x) { got.push_back(x); }, g.t);
  g.call(true, "service", "on=0");
  g.run(2000);
  CHECK(got.size() == 2 && code(got[1], "service_off"));
  for (const auto &f : g.sent) CHECK(!(f.size() > 11 && f[9] == 0x04 && f[10] == 0x5B));
}

// Who is on the bus, the Stop path: refused before a control unit is known, then queued, sent, stopped.
void nodes_and_stop() {
  Rig g({}, true);
  CHECK(code(g.con->stop(), "no_control_unit"));
  g.run(50);
  CHECK(code(g.call(false, "nodes"), "ok"));
  Response r = g.call(true, "nodes");
  CHECK(code(r, "scanned") && has(r, "\"addr\":\"0003\",\"type\":4,\"kind\":\"control_unit\"") &&
        has(r, "\"addr\":\"000A\",\"type\":10,\"kind\":\"receiver\""));
  CHECK(has(g.call(false, "info"), "\"control_unit\":{\"found\":true,\"addr\":\"0003\",\"count\":1}"));
  CHECK(code(g.call(true, "nodes", "auto=1"), "scanned_before") && code(g.call(true, "nodes"), "scanned"));
  g.call(true, "service", "on=1&confirm=1");
  g.call(true, "raw", "hex=0003 5090 01 01820364&wait_ms=0");  // Open
  g.run(1500);
  CHECK(g.s.state() == 2);
  g.run(1);
  r = g.con->stop();
  CHECK(code(r, "queued") && has(r, "\"stop\":1"));
  CHECK(code(g.con->stop(), "queued"));  // asked again before it went out: one Stop
  g.run(1);
  CHECK(g.sent.back() == frame(sim::CU, link::DEP, {0x01, 0x82, 0x02, 0x64}));
  g.run(1500);
  CHECK(g.s.state() != 2 && has(g.call(false, "info"), "\"stop\":{\"asked\":2,\"sent\":2,\"stopped\":2,\"failed\":0"));
  // POST stop through handle() too, when the host did not take it first
  CHECK(code(g.call(true, "stop"), "queued"));
  // the control_unit role has no control unit to stop and no scan
  Rig c;
  c.hub.cu_role = true;
  c.run(10);
  CHECK(code(c.con->stop(), "no_control_unit") && code(c.call(true, "nodes"), "role"));
  CHECK(has(c.call(false, "info"), "\"pages\":[\"remotes\",\"parameters\",\"bus\",\"settings\"]"));
  CHECK(has(g.call(false, "info"), "\"pages\":[\"status\",\"parameters\",\"diagnostics\",\"remotes\",\"bus\""));
  CHECK(has(g.call(false, "info"), "\"raw_send\":true") && has(c.call(false, "info"), "\"raw_send\":false"));
  // Two control units heard answering WHO: the Stop goes to the first one, info counts both
  Rig m;
  for (const uint8_t e : {0x05, 0x03}) {
    const Bytes who = link::make_frame(link::ME, {0x00, e}, link::DMP, {0x00, 0x04, 0x19, 0x01, 0x00, 0x04});
    m.con->tap('<', who.data(), who.size(), m.t);
  }
  CHECK(has(m.call(false, "info"), "\"control_unit\":{\"found\":true,\"addr\":\"0005\",\"count\":2}"));
  // The page's own scan: once since start, also with a control unit known (it reads each node's product)
  CHECK(code(m.call(true, "nodes", "auto=1"), "scanned") && code(m.call(true, "nodes", "auto=1"), "scanned_before"));
  Rig a;
  CHECK(has(a.call(false, "info"), "\"scanned\":false"));
  CHECK(code(a.call(true, "nodes", "auto=1"), "scanned") && has(a.call(false, "info"), "\"scanned\":true"));
  Rig b;
  b.s.cu_present = false;
  CHECK(code(b.call(true, "nodes", "auto=1"), "scanned") && !has(b.call(false, "info"), "\"found\":true"));
  CHECK(code(b.call(true, "nodes", "auto=1"), "scanned_before") && code(b.call(true, "nodes"), "scanned"));
}

// A Stop flood: at most one Stop waiting to go out and one status read after it; the bus goes quiet soon after the
// flood, and the heap stays flat during it.
void stop_flood() {
  Rig g;
  g.call(true, "nodes");
  g.run(100);
  const Bytes stop = frame(sim::CU, link::DEP, {0x01, 0x82, 0x02, 0x64});
  const size_t first = g.sent.size();
  const long before = live_blocks;
  long most = 0;
  for (int i = 0; i < 1000; i++) {
    CHECK(code(g.con->stop(), "queued"));
    g.run(10);
    most = std::max(most, live_blocks - before - long(g.sent.size() - first));  // the rig keeps every frame sent
  }
  const auto stops = std::count(g.sent.begin() + long(first), g.sent.end(), stop);
  CHECK(stops >= 10 && stops < 10000 / 20);
  CHECK(most < 100);
  g.run(2000);
  const size_t quiet = g.sent.size();
  g.run(3000);
  CHECK(g.sent.size() == quiet);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":1000,\"sent\":1000,\"stopped\":1000,\"failed\":0"));
  // The Stop passes the console's gate too: nothing goes while the host keeps the bus closed
  g.hub.open = false;
  const size_t closed = g.sent.size();
  g.con->stop();
  g.run(100);
  CHECK(g.sent.size() == closed && has(g.call(false, "info"), "\"failed\":1001,\"error\":\"bus_closed\""));
}

void frames_cursor() {
  console::Options o;
  o.ring = 32;  // one scan fits (its WHO and answers, then each node's 00/09-0B); six of them do not
  Rig g(o);
  g.call(true, "nodes");
  Response r = g.call(false, "frames", "since=0&n=2");
  CHECK(has(r, "\"next\":2") && has(r, "\"s\":0,") && has(r, "\"d\":\">\"") && has(r, "\"x\":\""));
  r = g.call(false, "frames", "since=2");
  CHECK(has(r, "\"s\":2,") && has(r, "\"d\":\"<\""));
  for (int i = 0; i < 5; i++) g.call(true, "nodes");
  r = g.call(false, "frames", "since=0&n=128");
  CHECK(has(r, "\"lost\":") && !has(r, "\"lost\":0,") && !has(r, "\"s\":0,"));
  CHECK(code(g.call(false, "frames", "n=x"), "args") && code(g.call(false, "frames", "since=-1"), "args"));
  CHECK(code(g.call(false, "frames", "n=4000000000"), "ok"));  // clamped
  r = g.call(false, "frames", "since=4000000000");
  CHECK(has(r, "\"frames\":[]"));
  // A response stops at about 4 KB of frames, however many are asked for; the cursor goes on from there
  console::Options big;
  big.ring = 256;
  Rig h(big);
  for (int i = 0; i < 10; i++) h.call(true, "nodes");  // about 150 frames: more than 4 KB, within the ring
  r = h.call(false, "frames", "since=0&n=1000");
  const size_t next = size_t(atol(r.body.c_str() + r.body.find("\"next\":") + 7));
  CHECK(code(r, "ok") && r.body.size() < 4096 + 1024 && next > 10 && next < 160);
  CHECK(has(h.call(false, "frames", "since=" + std::to_string(next) + "&n=1"), "\"s\":" + std::to_string(next) + ","));
}

// Two control units: a Stop for each, and each confirmed only by the unit it went to.
void stop_two_units() {
  Rig g;
  const link::Addr other{0x00, 0x05};  // the simulator does not play it: it never answers
  const auto stop_to = [](link::Addr to) { return frame(to, link::DEP, {0x01, 0x82, 0x02, 0x64}); };
  g.hub.has_cu = true;
  g.hub.cu = other;
  g.run(10);
  // A Stop for 0005 still waiting to go out when the target becomes 0003: one for 0003 goes out too
  CHECK(code(g.con->stop(), "queued"));
  g.con->step(g.t);
  g.hub.cu = sim::CU;
  CHECK(code(g.con->stop(), "queued"));
  g.con->step(g.t);
  g.run(50);
  CHECK(std::count(g.sent.begin(), g.sent.end(), stop_to(other)) == 1 && std::count(g.sent.begin(), g.sent.end(), stop_to(sim::CU)) == 1);
  // 0003 answers its status read (not moving); 0005 never does: Stop 1 is not confirmed, so neither is 2
  g.run(4000);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":2,\"sent\":2,\"stopped\":0,"));
  // A state from 0003 confirms nothing more; one from 0005 confirms its Stop, and with it both
  const auto state_from = [&](link::Addr from) {
    const Bytes e = link::make_frame(link::BROADCAST, from, link::DEP, {0x04, 0x02, 0x01, 0x00, 0x00, 0x00});
    g.con->tap('<', e.data(), e.size(), g.t);
  };
  state_from(sim::CU);
  CHECK(has(g.call(false, "info"), "\"stopped\":0,"));
  // Only a stopped state confirms (spec 7.1): pre-flashing, a search running, 112 do not
  for (uint8_t st : {0x06, 0x08, 0x09, 0x70}) {
    const Bytes e = link::make_frame(link::BROADCAST, other, link::DEP, {0x04, 0x02, st, 0x00, 0x00, 0x00});
    g.con->tap('<', e.data(), e.size(), g.t);
  }
  CHECK(has(g.call(false, "info"), "\"stopped\":0,"));
  state_from(other);
  CHECK(has(g.call(false, "info"), "\"stopped\":2,"));
  // A Stop to 0005 that failed (the bus closed): a later Stop to 0003, sent and confirmed, does not confirm it
  g.hub.cu = other;
  g.hub.open = false;
  CHECK(code(g.con->stop(), "queued"));
  g.run(50);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":3,\"sent\":2,\"stopped\":2,\"failed\":3,"));
  g.hub.open = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.con->stop(), "queued"));
  g.run(4000);
  state_from(sim::CU);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":4,\"sent\":4,\"stopped\":2,\"failed\":3,"));
  // 0005's own state does not confirm a Stop that never went out to it; a later one that did, confirmed, does
  state_from(other);
  CHECK(has(g.call(false, "info"), "\"stopped\":2,"));
  g.hub.cu = other;
  CHECK(code(g.con->stop(), "queued"));
  g.run(50);
  state_from(other);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":5,\"sent\":5,\"stopped\":5,"));
  // The unit gone before the asked Stop went out: failed for want of a unit, not as a cancellation
  CHECK(code(g.con->stop(), "queued"));
  g.hub.has_cu = false;
  g.con->step(g.t);
  CHECK(has(g.call(false, "info"), "\"stop\":{\"asked\":6,\"sent\":5,\"stopped\":5,\"failed\":6,\"error\":\"no_control_unit\""));
}

// The Stop alias cu/command cmd=02 is a Stop for the hosts too: taken first, never behind the cap. A motion request
// admitted (stamped) before a later Stop is refused when it runs; one admitted after it runs.
void stop_alias_and_stamp() {
  Request a;
  a.post = true;
  a.path = "cu/command";
  a.parse_query("cmd=02");
  CHECK(Console::is_stop(a));
  a.parse_query("cmd=03");
  CHECK(!Console::is_stop(a));
  a.parse_query("");
  a.parse_form("cmd=02");
  CHECK(Console::is_stop(a));
  a.post = false;
  CHECK(!Console::is_stop(a));
  Rig g({}, true);
  g.call(true, "nodes");
  CHECK(code(g.call(true, "cu/read"), "ok"));  // its command list
  g.call(true, "service", "on=1&confirm=1");
  auto stamped = [&](const char *path, const std::string &q, uint32_t stops) {
    Request r;
    r.post = true;
    r.path = path;
    r.parse_query(q);
    r.stamped = true;
    r.stops = stops;
    auto got = std::make_shared<std::unique_ptr<Response>>();
    g.con->handle(r, [got](Response x) { *got = std::make_unique<Response>(std::move(x)); }, g.t);
    for (int i = 0; i < 5000 && !*got; i++) g.step();
    CHECK(*got);
    return **got;
  };
  const uint32_t before = g.con->stops_now();
  CHECK(code(g.con->stop(), "queued"));
  CHECK(g.con->stops_now() != before);
  const size_t n = g.sent.size();
  CHECK(code(stamped("cu/command", "cmd=03", before), "dropped"));
  CHECK(code(stamped("cu/hold", "action=01&confirm=01", before), "dropped"));
  CHECK(code(stamped("cu/goto", "leaf1=10&leaf2=FFFF&confirm=10", before), "dropped"));
  CHECK(code(stamped("raw", "hex=0003 5090 01 01820364&wait_ms=0", before), "dropped"));
  g.run(1500);
  CHECK(std::none_of(g.sent.begin() + long(n), g.sent.end(), [](const Bytes &f) {
    return f == frame(sim::CU, link::DEP, {0x01, 0x82, 0x03, 0x64});
  }));
  CHECK(code(stamped("cu/read", "", before), "ok"));  // a read is no motion
  CHECK(code(stamped("cu/command", "cmd=03", g.con->stops_now()), "sent"));
  // A Stop the bus refused (transmit closed) still counts for the stamp: motion admitted before it stays refused
  g.run(1500);
  const uint32_t pre = g.con->stops_now();
  g.hub.open = false;
  CHECK(code(g.con->stop(), "queued"));
  g.run(50);
  CHECK(has(g.call(false, "info"), "\"error\":\"bus_closed\""));
  CHECK(g.con->stops_now() != pre);
  g.hub.open = true;
  CHECK(code(stamped("cu/command", "cmd=03", pre), "dropped"));
}

// The HTTP side's decisions, as both hosts make them.
void intake_rules() {
  using namespace console::intake;
  CHECK(console_path("/console") && console_path("/console/api/info") && !console_path("/consoles") && !console_path("/"));
  CHECK(route(false, "/console") == Route::HOME && route(false, "/console/") == Route::PAGE);
  CHECK(route(true, "/console/") == Route::NOT_FOUND && route(true, "/console/api/stop") == Route::API);
  CHECK(route(false, "/console/api/") == Route::NOT_FOUND && route(false, "/console/x") == Route::NOT_FOUND);
  // The header's value is exactly 1
  CHECK(header_ok("1") && !header_ok("0") && !header_ok("") && !header_ok(nullptr) && !header_ok("11"));
  // A POST: the header, no body, no Content-Type but a form's
  CHECK(claim_post(true, 0, nullptr) && claim_post(true, 0, "Application/X-WWW-Form-Urlencoded; charset=utf-8"));
  CHECK(!claim_post(false, 0, nullptr) && !claim_post(true, 1, nullptr) && !claim_post(true, 5000000, "text/plain"));
  CHECK(!claim_post(true, 0, "application/json") && !claim_post(true, 0, "multipart/form-data; boundary=x"));
  CHECK(claim_post(true, 0, " application/x-www-form-urlencoded ;x") && !claim_post(true, 0, "text/application/x-www-form-urlencoded"));
  CHECK(!claim_post(true, 0, "application/x-www-form-urlencoded-not") && !claim_post(true, 0, ""));
  // a form body up to FORM_MAX
  CHECK(claim_post(true, FORM_MAX, "application/x-www-form-urlencoded; charset=UTF-8") && claim_post(true, 9, "application/x-www-form-urlencoded"));
  CHECK(!claim_post(true, FORM_MAX + 1, "application/x-www-form-urlencoded") && !claim_post(true, 9, "application/json"));
  // What the server reads before asking the handlers: no type or a form's; every such POST is claimed and answered
  CHECK(body_read_first(nullptr) && body_read_first(" Application/X-WWW-Form-Urlencoded ; charset=utf-8"));
  CHECK(!body_read_first("application/json") && !body_read_first("multipart/form-data; boundary=x") && !body_read_first(""));
  CHECK(refuse_post(true, 0, nullptr, true).status == 0 && refuse_post(true, 9, "application/x-www-form-urlencoded", true).status == 0);
  CHECK(refuse_post(false, 0, nullptr, false).status == 403 && std::string(refuse_post(false, 0, nullptr, false).code) == "header");
  CHECK(refuse_post(true, 1, nullptr, true).status == 400 && std::string(refuse_post(true, FORM_MAX + 1, "application/x-www-form-urlencoded", true).code) == "body");
  CHECK(refuse_post(true, 0, nullptr, false).status == 403 && std::string(refuse_post(true, 0, nullptr, false).code) == "host");
  // The form body whole: as long as announced, no NUL padding of a short read
  CHECK(form_whole("a=1", 3) && form_whole("", 0) && !form_whole(std::string("a=1\0\0", 5), 5) && !form_whole("a=1", 4));
  // The firmware upload: header, the raw image type, a length, service mode
  CHECK(claim_upload(true, 1000, "application/octet-stream", true) && claim_upload(true, 1, " Application/Octet-Stream ; x", true));
  CHECK(!claim_upload(false, 1000, "application/octet-stream", true) && !claim_upload(true, 1000, "application/octet-stream", false));
  CHECK(!claim_upload(true, 0, "application/octet-stream", true) && !claim_upload(true, 1000, nullptr, true));
  CHECK(upload_commit(true) && !upload_commit(false));
  CHECK(!claim_upload(true, 1000, "multipart/form-data; boundary=x", true) && !claim_upload(true, 1000, "application/x-www-form-urlencoded", true));
  CHECK(closed_update(true, "/update") && !closed_update(false, "/update") && !closed_update(true, "/update/x"));
  // Only the upload's body reaches the uploader; an app image's first bytes (ESP-IDF image format)
  CHECK(upload_body("/console/api/ota") && !upload_body("/update") && !upload_body("/console/api/ota2") && !upload_body(""));
  uint8_t img[40] = {0xE9};
  img[32] = 0x32, img[33] = 0x54, img[34] = 0xCD, img[35] = 0xAB;
  CHECK(app_image(img, 36) && app_image(img, 40) && !app_image(img, 35) && !app_image(nullptr, 40));
  img[0] = 0xFF;
  CHECK(!app_image(img, 40));
  img[0] = 0xE9, img[35] = 0xAC;
  CHECK(!app_image(img, 40));
  // A full cap still routes a Stop
  Cap cap(2);
  CHECK(admit(false, cap) == Admit::QUEUE && admit(false, cap) == Admit::QUEUE && admit(false, cap) == Admit::BUSY);
  CHECK(admit(true, cap) == Admit::STOP && cap.in_flight() == 2);
  cap.end();
  CHECK(admit(false, cap) == Admit::QUEUE && cap.in_flight() == 2);
  // Five wrong logins in a row lock out for 30 s; a right one in between starts the count again
  Throttle th;
  const uint32_t t = 0xFFFFF000u;  // the lockout runs across the clock's wrap
  for (int i = 0; i < 4; i++) CHECK(!th.failed(t));
  th.ok();
  for (int i = 0; i < 4; i++) CHECK(!th.failed(t));
  CHECK(!th.locked(t) && th.failed(t + 1));
  CHECK(th.locked(t + 1) && th.locked(t + 30000) && !th.locked(t + 30001) && !th.locked(t + 1));
  CHECK(!th.failed(t + 40000));  // the count started again
  // The same wrong credentials again count once (a tab polling with an old login); new guesses count; reset unlocks
  Throttle k;
  for (int i = 0; i < 20; i++) CHECK(!k.failed(t, 7));
  for (uint32_t i = 1; i < 4; i++) CHECK(!k.failed(t, 100 + i));  // 4 tries counted so far
  CHECK(k.locked(t) == false && k.failed(t, 200) && k.locked(t));
  k.reset();
  CHECK(!k.locked(t) && !k.failed(t, 300));
  // Host: standalone (its own addresses), no login (any IPv4 literal); <name>.local in both
  const std::vector<std::string> own = {"192.168.4.1", "10.0.0.7", ""};
  CHECK(host_ok("192.168.4.1", "Gate-1", own, false) && host_ok("10.0.0.7:80", "Gate-1", own, false));
  CHECK(host_ok("GATE-1.local.", "Gate-1", own, false) && host_ok("gate-1.local:8080", "Gate-1", own, false));
  CHECK(!host_ok("10.0.0.8", "Gate-1", own, false) && !host_ok("evil.example", "Gate-1", own, false));
  CHECK(!host_ok("", "Gate-1", own, false) && !host_ok("[::1]", "Gate-1", own, false) && !host_ok(":80", "Gate-1", own, false));
  CHECK(!host_ok("gate-1.local.evil.example", "Gate-1", own, true) && !host_ok("other.local", "Gate-1", own, true));
  CHECK(host_ok("10.0.0.8", "Gate-1", {}, true) && host_ok("127.0.0.1:8099", "Gate-1", {}, true));
  for (const char *h : {"evil.example", "1.2.3.4.evil.example", "256.1.1.1", "1.2.3", "1.2.3.4.5", "1..2.3", "1.2.3.4a"})
    CHECK(!host_ok(h, "Gate-1", {}, true));
  // A port: digits, 1-65535
  CHECK(host_ok("10.0.0.7:65535", "Gate-1", own, false) && host_ok("gate-1.local:1", "Gate-1", own, false));
  for (const char *h : {"10.0.0.7:", "10.0.0.7:0", "10.0.0.7:65536", "10.0.0.7:99999999999", "10.0.0.7:8x", "10.0.0.7:80:80",
                        "10.0.0.7: 80", "gate-1.local:+80"})
    CHECK(!host_ok(h, "Gate-1", own, false));
}

// Every error carries ok:false, a code and a text.
void codes_everywhere() {
  Rig g({}, true);
  std::vector<Response> bad = {
      g.call(false, "nope"), g.call(true, "info"), g.call(false, "stop"), g.call(false, "raw"),
      g.call(true, "service"), g.call(true, "service", "on=1"), g.call(false, "frames", "n=x"),
      g.call(true, "raw", "hex=00"), Console::busy(), Console::error(429, "locked", "x"), g.con->stop(),
  };
  for (const auto &r : bad) {
    CHECK(r.status >= 400 && r.type == "application/json");
    CHECK(r.body.rfind("{\"ok\":false,\"code\":\"", 0) == 0 && has(r, "\"error\":\""));
  }
  for (const char *p : {"info", "service", "frames", "nodes"}) CHECK(g.call(false, p).body.rfind("{\"ok\":true,\"code\":\"", 0) == 0);
  CHECK(code(bad[0], "not_found") && code(bad[1], "method") && code(bad[2], "method"));
}

// The receiver pages: list read as a job, learn, remove, enable, the configuration word, the PIN; service mode and
// validation before any frame (spec 6.3-6.6, 9.5).
void receiver_pages() {
  Rig g;
  Response r = g.call(false, "remotes");
  CHECK(code(r, "ok") && has(r, "\"job\":null") && has(r, "\"rows\":[]") && has(r, "\"listed\":false"));
  // the list: a read, free; from slot 0 until roles::LIST_EMPTY_RUN (8) empty slots in a row
  r = g.call(true, "remotes/read");
  CHECK(code(r, "started") && has(r, "\"kind\":\"list\""));
  CHECK(code(g.call(true, "remotes/read"), "job_running"));
  CHECK(code(g.call(true, "receiver/read"), "job_running"));
  r = job_end(g);
  CHECK(has(r, "\"code\":\"done\"") && has(r, "\"listed\":true") && has(r, "\"read\":" + std::to_string(1 + roles::LIST_EMPTY_RUN)) && has(r, "\"lost\":0"));
  CHECK(has(r, "{\"slot\":0,\"serial\":\"000101\",\"disabled\":false,\"key\":0,\"cmd\":0,\"counter\":5,\"len\":8,"
               "\"function\":\"whole remote\"}"));
  CHECK(sent(g, 0x0A, 0x25, proto::OP_GET) == 1 + roles::LIST_EMPTY_RUN && g.hub.lists == 1 && g.hub.last_rows == 1);
  // every write class refused without service mode, before any frame
  const size_t before = g.sent.size();
  for (const auto &[path, q] : std::vector<std::pair<const char *, const char *>>{
           {"remotes/learn", ""}, {"remotes/remove", "slot=0&serial=000101"}, {"remotes/enable", "slot=0&serial=000101&on=0"},
           {"receiver/bit", "bit=9&on=1"}, {"receiver/pin", "|value=1234&value2=1234"}})
    CHECK(code(g.call(true, path, q), "service_off"));
  CHECK(g.sent.size() == before);
  // GET receiver never touches the bus; the word and the coding type are read by POST receiver/read, the PIN's value
  // and whether the keys are set only in service mode (spec 6.5, 6.13)
  r = g.call(false, "receiver");
  CHECK(code(r, "ok") && has(r, "\"read\":false") && has(r, "\"pin\":null") && g.sent.size() == before);
  r = g.call(true, "receiver/read");
  CHECK(code(r, "ok") && has(r, "\"word\":\"FFFD\"") && has(r, "{\"bit\":1,\"name\":\"Stop exactly on key release\",\"active\":true}"));
  CHECK(has(r, "\"pin\":{\"managed\":false,\"value\":null,\"unknown\":false}") && has(r, "{\"bit\":8,"));
  CHECK(sent(g, 0x0A, 0x10, proto::OP_GET) == 0 && g.hub.words == 1 && g.hub.last_word == 0xFFFD);
  CHECK(has(r, "\"coding\":{\"hex\":\"5E\",\"decoded\":true,\"defined\":true,\"types\":[\"FloR\"]}") && has(r, "{\"reg\":\"33\",\"name\":\"Distributor key\",\"state\":\"unknown\"}"));
  for (uint8_t k = 0x31; k <= 0x35; k++) CHECK(sent(g, 0x0A, k, proto::OP_GET) == 0);
  const size_t before1 = g.sent.size();
  CHECK(has(g.call(false, "receiver"), "\"word\":\"FFFD\"") && g.sent.size() == before1);
  g.call(true, "service", "on=1&confirm=1");
  r = g.call(true, "receiver/read");
  CHECK(has(r, "\"pin\":{\"managed\":false,\"value\":0,\"unknown\":false}"));
  for (uint8_t k = 0x31; k <= 0x35; k++) CHECK(sent(g, 0x0A, k, proto::OP_GET) == 1);
  // set or unset, never a value; the bus view shows the bytes as received, service mode or not, never decoded (spec 6.5)
  CHECK(has(r, "\"keys\":[{\"reg\":\"31\",\"index\":0,\"state\":\"set\"},{\"reg\":\"31\",\"index\":1,\"state\":\"unset\"}"));
  CHECK(has(r, "{\"reg\":\"32\",\"name\":\"Altera key\",\"state\":\"unset\"},{\"reg\":\"33\",\"name\":\"Distributor key\",\"state\":\"set\"}"));
  CHECK(!has(r, "6B2E") && !has(r, "5A17") && !has(r, "27438"));
  std::string view;
  for (uint32_t s = 0; s < 400; s += 8) view += g.call(false, "frames", "since=" + std::to_string(s) + "&n=8").body;
  CHECK(has({200, "", view}, "19 02 00 6B 2E") && has({200, "", view}, "0A/33 Distributor key: (hidden)") && !has({200, "", view}, "27438"));
  g.call(true, "service", "on=0");
  view.clear();
  for (uint32_t s = 0; s < 400; s += 8) view += g.call(false, "frames", "since=" + std::to_string(s) + "&n=8").body;
  CHECK(has({200, "", view}, "19 02 00 6B 2E") && has({200, "", view}, "0A/33 Distributor key: (hidden)"));
  CHECK(has({200, "", view}, "PIN: (hidden)") && has({200, "", view}, "-- --"));  // the PIN still masked out of service mode
  g.call(true, "service", "on=1&confirm=1");
  // validation before any frame
  const size_t before2 = g.sent.size();
  for (const auto &[path, q, c] : std::vector<std::tuple<const char *, const char *, const char *>>{
           {"remotes/remove", "slot=5&serial=000101", "not_listed"}, {"remotes/remove", "slot=0&serial=000102", "not_listed"},
           {"remotes/remove", "slot=0&serial=zz", "args"},             {"remotes/remove", "slot=1024&serial=000101", "args"},
           {"remotes/enable", "slot=0&serial=000101&on=2", "args"},     {"receiver/bit", "bit=8&on=1", "args"},
           {"receiver/bit", "bit=5&on=1", "args"},                      {"receiver/bit", "bit=16&on=1", "args"},
           {"receiver/bit", "bit=9", "args"},                           {"receiver/pin", "|value=4294967296&value2=4294967296", "args"},
           {"receiver/pin", "|value=12", "confirm"},                     {"remotes/learn", "cmd=16", "args"},
           {"receiver/pin", "|value=12&value2=13", "confirm"},          {"receiver/pin", "confirm=1|value=12", "confirm"},
           {"receiver/pin", "confirm=1|value=0", "confirm"},           {"receiver/pin", "|value=0", "confirm"},
           {"receiver/pin", "value=12&value2=12", "secret_in_query"},  {"receiver/pin", "value2=12|value=12", "secret_in_query"},
           {"remotes/learn", "seconds=5", "args"},                      {"remotes/learn", "seconds=121", "args"}})
    CHECK(code(g.call(true, path, q), c));
  CHECK(g.sent.size() == before2);
  // one bit: read, change, write, read back (spec 6.6); GET receiver shows what was read back
  r = g.call(true, "receiver/bit", "bit=9&on=1");
  CHECK(code(r, "set") && has(r, "\"word\":\"FDFD\"") && g.s.value(0x0A, 0x40) == (Bytes{0xFD, 0xFD}) && g.hub.last_word == 0xFDFD);
  CHECK(has(g.call(false, "receiver"), "\"word\":\"FDFD\""));
  CHECK(code(g.call(true, "receiver/bit", "bit=9&on=0"), "set") && g.s.value(0x0A, 0x40) == (Bytes{0xFF, 0xFD}));
  // the PIN, then cleared; bit 8 follows (spec 6.5)
  r = g.call(true, "receiver/pin", "|value=1234&value2=1234");
  CHECK(code(r, "pin_set") && g.s.value(0x0A, 0x10) == (Bytes{0x00, 0x00, 0x04, 0xD2}) && g.s.value(0x0A, 0x40) == (Bytes{0xFE, 0xFD}));
  CHECK(has(g.call(false, "receiver"), "\"pin\":{\"managed\":true,\"value\":1234,\"unknown\":false}"));
  CHECK(code(g.call(true, "receiver/pin", "confirm=clear|value=0"), "pin_cleared") && g.s.value(0x0A, 0x40) == (Bytes{0xFF, 0xFD}));
  CHECK(g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0, 0}));
  // disable, enable: the serial's top bit (spec 9.5); the console's list follows; the host is told to read its own
  r = g.call(true, "remotes/enable", "slot=0&serial=000101&on=0");
  CHECK(code(r, "disabled") && (g.s.slot(0)[2] & 0x80) && has(g.call(false, "remotes"), "\"disabled\":true"));
  CHECK(code(g.call(true, "remotes/enable", "slot=0&serial=000101&on=0"), "unchanged"));
  CHECK(code(g.call(true, "remotes/enable", "slot=0&serial=000101&on=1"), "enabled") && !(g.s.slot(0)[2] & 0x80));
  CHECK(g.hub.lists == 1 && g.hub.changed == 2);
  // learn: the first remote reported, stored in the first free slot, once (spec 6.3, 6.4)
  const int stores = sent(g, 0x0A, 0x25, proto::OP_SET);
  r = g.call(true, "remotes/learn", "seconds=30");
  CHECK(code(r, "started") && has(r, "\"kind\":\"learn\""));
  CHECK(code(g.call(true, "remotes/remove", "slot=0&serial=000101"), "job_running"));
  r = job_end(g);
  CHECK(has(r, "\"code\":\"stored\"") && has(r, "{\"serial\":\"0A0B0C\",\"key\":2,") && has(r, "\"stored\":true"));
  CHECK(has(r, "\"note\":null") && g.hub.changed == 3 && has(r, "\"listed\":false"));  // the list lacks it now
  CHECK(g.s.slots_used() == 2 && !g.s.learning() && sent(g, 0x0A, 0x26, proto::OP_SET) >= 2);
  CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == stores + 1);
  // Mode II, command 3 for the reported key (spec 6.7); learn mode ends at the first report, not at the window's end
  g.s.learn_serial = 0x0C0B0A;
  const uint32_t t0 = g.t;
  CHECK(code(g.call(true, "remotes/learn", "cmd=3&seconds=120"), "started"));
  CHECK(has(job_end(g), "\"code\":\"stored\"") && g.t - t0 < 10000);
  const uint8_t m2[] = {0x0A, 0x0B, 0x0C, 0x20};
  CHECK(g.s.slots_used() == 3 && !memcmp(g.s.slot(2), m2, 4) && (g.s.slot(2)[6] >> 4) == 3);
  // a serial with its top bit set: stored, with a note that it will read as disabled (spec 9.5)
  g.s.learn_serial = 0x800707;
  CHECK(code(g.call(true, "remotes/learn", "seconds=30"), "started"));
  r = job_end(g);
  CHECK(has(r, "\"code\":\"stored\"") && has(r, "\"note\":\"serial_top_bit\""));
  // learn with nobody pressing: cancelled, timed out; learn mode switched off either way
  g.s.learn_serial = 0;
  CHECK(code(g.call(true, "remotes/learn", "seconds=10"), "started"));
  g.run(2000);
  CHECK(g.s.learning() && code(g.call(true, "remotes/cancel"), "cancelled"));
  CHECK(has(job_end(g), "\"code\":\"cancelled\"") && !g.s.learning());
  CHECK(code(g.call(true, "remotes/cancel"), "idle"));
  CHECK(code(g.call(true, "remotes/learn", "seconds=10"), "started"));
  r = job_end(g, 20000);
  CHECK(has(r, "\"code\":\"timeout\"") && !g.s.learning());
  // service mode off during a session: it ends, and learn mode off still goes out (free)
  CHECK(code(g.call(true, "remotes/learn", "seconds=60"), "started"));
  g.run(2000);
  const int offs = sent(g, 0x0A, 0x26, proto::OP_SET);
  g.call(true, "service", "on=0");
  CHECK(has(job_end(g), "\"code\":\"cancelled\"") && !g.s.learning() && sent(g, 0x0A, 0x26, proto::OP_SET) == offs + 1);
  // remove: the slot read again first
  g.call(true, "service", "on=1&confirm=1");
  CHECK(has(job_end(g), "\"code\":\"cancelled\""));
  const int changed = g.hub.changed;
  r = g.call(true, "remotes/remove", "slot=0&serial=000101");
  CHECK(code(r, "removed") && g.s.slots_used() == 3 && !has(g.call(false, "remotes"), "\"slot\":0,"));
  CHECK(g.hub.lists == 1 && g.hub.changed == changed + 1);
  CHECK(code(g.call(true, "remotes/remove", "slot=0&serial=000101"), "not_listed"));
  // a list read cancelled
  CHECK(code(g.call(true, "remotes/read"), "started"));
  g.run(30);
  CHECK(code(g.call(true, "remotes/cancel"), "cancelled") && has(job_end(g), "\"code\":\"cancelled\""));
  CHECK(has(g.call(false, "remotes"), "\"listed\":false"));
  // every slot, on request
  CHECK(code(g.call(true, "remotes/read", "all=1"), "started"));
  r = job_end(g, 300000);
  CHECK(has(r, "\"code\":\"done\"") && has(r, "\"all\":true") && has(r, "\"read\":1024") && has(r, "\"at\":1023"));
}

// The bus view hides a secret's value unless service mode is on (spec 6.5)
void receiver_secret_frames() {
  Rig g;
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "receiver/pin", "|value=2468&value2=2468"), "pin_set"));  // 00 00 09 A4, big-endian (spec 6.5)
  Response r = g.call(false, "frames", "since=0&n=64");
  CHECK(has(r, "00 00 09 A4"));
  g.call(true, "service", "on=0");
  std::string all;
  for (uint32_t s = 0; s < 400; s += 64) all += g.call(false, "frames", "since=" + std::to_string(s) + "&n=64").body;
  CHECK(!has(Response{200, "", all}, "09 A4") && has(Response{200, "", all}, "PIN = (hidden)") && has(Response{200, "", all}, "-- -- -- --"));
  CHECK(has(Response{200, "", all}, "PIN: (hidden)"));
  // Junk and a frame that does not check out can hold a secret's bytes too: none shown outside service mode
  const uint8_t junk[] = {0xA4, 0x09, 0x00, 0x00};
  Bytes cut = link::make_frame(link::ME, sim::RX, link::DMP, {0x0A, 0x10, 0x19, 0x04, 0x00, 0xA4, 0x09, 0x00, 0x00});
  cut.back() ^= 0xFF;
  const uint32_t at = uint32_t(atol(g.call(false, "frames").body.c_str() + g.call(false, "frames").body.find("\"head\":") + 7));
  g.con->tap('!', junk, sizeof junk, g.t);
  g.con->tap('<', cut.data(), cut.size(), g.t);
  r = g.call(false, "frames", "since=" + std::to_string(at));
  CHECK(!has(r, "A4 09") && has(r, "\"h\":\"-- -- -- --\",\"x\":\"\"") && !has(r, "A4"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(has(g.call(false, "frames", "since=" + std::to_string(at)), "A4 09 00 00"));
  CHECK(code(g.call(true, "receiver/pin", "confirm=clear|value=0"), "pin_cleared"));
}

// A PIN change interrupted after any write never leaves PIN management on without the PIN asked for (spec 6.5, 6.6)
void receiver_pin_interrupted() {
  for (int budget = 0; budget <= 1; budget++) {
    {  // set: the PIN first, management last
      Rig g;
      g.call(true, "service", "on=1&confirm=1");
      g.s.rx_set_budget = budget;
      Response r = g.call(true, "receiver/pin", "|value=4321&value2=4321");
      const bool managed = !(g.s.value(0x0A, 0x40)[0] & 0x01);
      CHECK(!managed && code(r, budget ? "pin_partial" : "device_refused"));
      CHECK(g.s.value(0x0A, 0x10) == (budget ? Bytes{0, 0, 0x10, 0xE1} : Bytes{0, 0, 0, 0}));
      CHECK(g.hub.words == 0 && has(g.call(false, "receiver"), "\"read\":false"));
    }
    {  // clear: management off first, the PIN last
      Rig g;
      g.call(true, "service", "on=1&confirm=1");
      CHECK(code(g.call(true, "receiver/pin", "|value=4321&value2=4321"), "pin_set"));
      const int words = g.hub.words;
      g.s.rx_set_budget = budget;
      Response r = g.call(true, "receiver/pin", "confirm=clear|value=0");
      const bool managed = !(g.s.value(0x0A, 0x40)[0] & 0x01);
      CHECK(code(r, budget ? "pin_clear_partial" : "device_refused") && g.hub.words == words);
      CHECK(budget ? !managed && g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0x10, 0xE1}) : managed);
      CHECK(!budget || has(r, "PIN management is off, but the PIN clear could not be verified"));
    }
  }
}

// Service mode turned off ends a learn session, not a list read (a read needs no service mode)
void receiver_service_off_list() {
  Rig g;
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "remotes/read"), "started"));
  g.run(200);
  g.call(true, "service", "on=0");
  Response r = job_end(g);
  CHECK(has(r, "\"code\":\"done\"") && has(r, "\"listed\":true"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "remotes/learn", "seconds=30"), "started"));
  g.run(200);
  g.call(true, "service", "on=0");
  CHECK(!has(job_end(g), "\"code\":\"stored\""));
}

// A remove whose SET went out and whose ACK wait a Stop interrupted: the outcome is unknown, so the host re-reads
void receiver_write_interrupted() {
  Rig g;
  g.call(true, "nodes");  // a unit known: the Stop goes out
  CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
  g.call(true, "service", "on=1&confirm=1");
  const int changed = g.hub.changed;
  Request r;
  r.post = true;
  r.path = "remotes/remove";
  r.parse_query("slot=0&serial=000101");
  auto got = std::make_shared<std::unique_ptr<Response>>();
  g.con->handle(r, [got](Response x) { *got = std::make_unique<Response>(std::move(x)); }, g.t);
  for (int i = 0; i < 5000 && sent(g, 0x0A, 0x25, proto::OP_SET) == 0; i++) g.step();
  CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == 1);
  g.con->stop();
  for (int i = 0; i < 5000 && !*got; i++) g.step();
  CHECK(*got && code(**got, "interrupted") && g.hub.changed == changed + 1);
  // One that went out and could not be read back (the receiver silent from then on): the list is no longer the whole
  Rig h;
  CHECK(code(h.call(true, "remotes/read"), "started") && has(job_end(h), "\"listed\":true"));
  h.call(true, "service", "on=1&confirm=1");
  auto got2 = std::make_shared<std::unique_ptr<Response>>();
  h.con->handle(r, [got2](Response x) { *got2 = std::make_unique<Response>(std::move(x)); }, h.t);
  for (int i = 0; i < 5000 && sent(h, 0x0A, 0x25, proto::OP_SET) == 0; i++) h.step();
  h.s.rx_silent = true;
  for (int i = 0; i < 20000 && !*got2; i++) h.step();
  h.s.rx_silent = false;
  CHECK(*got2 && !code(**got2, "removed") && has(h.call(false, "remotes"), "\"listed\":false"));
}

// The slot changes between the write and its read-back (spec 6.3): an empty slot is no remote, the row goes; a record
// that is neither the one written nor the row's own leaves the list no longer the whole list.
void receiver_readback_reconciles() {
  for (int c = 0; c < 2; c++) {
    const bool del = c == 1;
    Rig g;
    CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
    g.call(true, "service", "on=1&confirm=1");
    Request r;
    r.post = true;
    r.path = del ? "remotes/remove" : "remotes/enable";
    r.parse_query("slot=0&serial=000101&on=0");
    auto got = std::make_shared<std::unique_ptr<Response>>();
    g.con->handle(r, [got](Response x) { *got = std::make_unique<Response>(std::move(x)); }, g.t);
    for (int i = 0; i < 5000 && sent(g, 0x0A, 0x25, proto::OP_SET) == 0; i++) g.step();
    CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == 1);
    uint8_t *slot = const_cast<uint8_t *>(g.s.slot(0));  // another writer, between the SET and its read-back
    std::fill_n(slot, 8, del ? 0x00 : 0xFF);
    if (del) slot[0] = 2;
    for (int i = 0; i < 5000 && !*got; i++) g.step();
    const Response rows = g.call(false, "remotes");
    CHECK(*got && !code(**got, "removed") && !code(**got, "disabled") && !has(rows, "7FFFFF"));
    CHECK(del ? has(rows, "\"listed\":false") : !has(rows, "\"slot\":0,") && has(rows, "\"listed\":true"));
  }
}

// The host's own receiver client and the console's never run at once; a stale list, an incomplete list, a refusing and
// a silent receiver, the bus closing.
void receiver_two_clients() {
  Rig g;
  roles::OxiClient own(g.hub.wire, sim::RX, roles::read_only());
  g.hub.own = &own;
  g.call(true, "service", "on=1&confirm=1");
  CHECK(has(job_end(g), "\"job\":null"));
  CHECK(code(g.call(true, "remotes/read"), "started") && g.con->receiver_busy());
  CHECK(has(job_end(g), "\"code\":\"done\"") && !g.con->receiver_busy());
  // the host's operation runs: the console waits for it
  bool done = false;
  own.read_slots(0, 20, nullptr, [&](const roles::SlotScan &) { done = true; }, g.t);
  for (const auto &[path, q] : std::vector<std::pair<const char *, const char *>>{
           {"remotes/read", ""}, {"remotes/learn", ""}, {"remotes/remove", "slot=0&serial=000101"},
           {"receiver/bit", "bit=9&on=1"}, {"receiver/pin", "|value=1&value2=1"}, {"receiver/read", ""}})
    CHECK(code(g.call(true, path, q), "receiver_busy"));
  for (int i = 0; i < 20000 && !done; i++) g.step();
  CHECK(done && code(g.call(true, "receiver/bit", "bit=9&on=1"), "set"));
  // two requests at once: the second waits for nothing, it is refused while the first runs
  auto first = std::make_shared<std::unique_ptr<Response>>();
  Request a;
  a.post = true;
  a.path = "receiver/bit";
  a.parse_query("bit=9&on=0");
  g.con->handle(a, [first](Response x) { *first = std::make_unique<Response>(std::move(x)); }, g.t);
  CHECK(code(g.call(true, "receiver/pin", "|value=5&value2=5"), "in_progress") && g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0, 0}));
  for (int i = 0; i < 5000 && !*first; i++) g.step();
  CHECK(*first && code(**first, "set"));
  // the list is stale: the slot holds another remote now, so nothing is written
  const transport::AllowList memory({}, {{0x0A, 0x25}});
  roles::OxiClient writer(g.hub.wire, sim::RX, memory);
  bool w = false;
  writer.store({0x07, 0x07, 0x07, 0x00, 0x01, 0x00, 0x00, 0x00}, 0, [&](const roles::Written &) { w = true; }, g.t);
  for (int i = 0; i < 5000 && !w; i++) g.step();
  const int sets = sent(g, 0x0A, 0x25, proto::OP_SET);
  CHECK(code(g.call(true, "remotes/remove", "slot=0&serial=000101"), "changed"));
  CHECK(code(g.call(true, "remotes/enable", "slot=0&serial=000101&on=0"), "changed"));
  CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == sets && g.s.slot(0)[2] == 0x07);
  // a slot lost to the line: the list is partial, not the list, and the host does not get it; the slot does not count
  // as empty, so a remote one slot past the empty run is still found
  writer.store({0x08, 0x08, 0x08, 0x00, 0x01, 0x00, 0x00, 0x00}, 1 + roles::LIST_EMPTY_RUN, [&](const roles::Written &) { w = true; }, g.t);
  for (int i = 0; i < 5000 && g.s.slots_used() < 2; i++) g.step();
  g.s.rx_drop_slot = 5;
  const int lists = g.hub.lists;
  CHECK(code(g.call(true, "remotes/read"), "started"));
  Response r = job_end(g);
  CHECK(has(r, "\"code\":\"partial\"") && has(r, "\"lost\":1") && has(r, "\"listed\":false") &&
        has(r, "{\"slot\":" + std::to_string(1 + roles::LIST_EMPTY_RUN) + ","));
  CHECK(g.hub.lists == lists);
  g.s.rx_drop_slot = -1;
  // a receiver that refuses every write (spec 4.3), one that answers nothing
  g.s.rx_refuse_sets = true;
  CHECK(code(g.call(true, "receiver/bit", "bit=10&on=1"), "device_refused"));
  CHECK(code(g.call(true, "receiver/pin", "|value=99&value2=99"), "device_refused") && g.s.value(0x0A, 0x10) == (Bytes{0, 0, 0, 0}));
  g.s.rx_refuse_sets = false;
  g.s.rx_silent = true;
  CHECK(code(g.call(true, "receiver/read", "", 20000), "no_reply"));
  CHECK(code(g.call(true, "remotes/read"), "started"));
  r = job_end(g);
  CHECK(has(r, "\"code\":\"no_reply\"") && has(r, "\"unread\":5") && has(r, "\"listed\":false") && g.hub.lists == lists);
  g.s.rx_silent = false;
  // the bus closes mid-list: the read ends there, at the first slot refused
  CHECK(code(g.call(true, "remotes/read"), "started"));
  g.run(90);
  g.hub.open = false;
  r = job_end(g, 20000);
  CHECK(has(r, "\"code\":\"bus_closed\"") && has(r, "\"unread\":1") && sent(g, 0x0A, 0x25, proto::OP_GET) < 400);
  CHECK(code(g.call(true, "remotes/read"), "bus_closed") && code(g.call(true, "receiver/read"), "bus_closed"));
}

// The memory erase (spec 6.12): service mode, one of three values, confirm repeating it, all before any frame; then a job
// that waits and reads slot 0 until it is empty; the list shown goes at once.
void receiver_erase() {
  Rig g;
  CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
  CHECK(code(g.call(true, "remotes/erase", "what=01&confirm=01"), "service_off"));
  g.call(true, "service", "on=1&confirm=1");
  const size_t before = g.sent.size();
  for (const auto &[q, c] : std::vector<std::pair<const char *, const char *>>{
           {"", "args"}, {"what=00&confirm=00", "args"}, {"what=03&confirm=03", "args"}, {"what=1&confirm=1", "args"},
           {"what=all&confirm=all", "args"}, {"what=FF", "confirm"}, {"what=FF&confirm=01", "confirm"},
           {"what=02&confirm=FF", "confirm"}})
    CHECK(code(g.call(true, "remotes/erase", q), c));
  CHECK(g.sent.size() == before && g.s.delete_hits == 0);
  const int changed = g.hub.changed;
  // the settings as read before: a 01 erase keeps them, 02 and FF do not (spec 6.12)
  CHECK(has(g.call(true, "receiver/read"), "\"read\":true") && has(g.call(false, "receiver"), "\"state\":\"set\""));
  Response r = g.call(true, "remotes/erase", "what=01&confirm=01");
  CHECK(code(r, "started") && has(job_end(g), "\"code\":\"erased\""));
  CHECK(has(g.call(false, "receiver"), "\"read\":true") && g.hub.settings == 0);
  r = g.call(true, "remotes/erase", "what=ff&confirm=FF");
  CHECK(code(r, "started") && has(r, "\"kind\":\"erase\"") && has(r, "\"what\":\"FF\"") && has(r, "\"left_s\":8"));
  CHECK(has(g.call(false, "remotes"), "\"rows\":[]") && code(g.call(true, "remotes/read"), "job_running"));
  r = job_end(g);
  CHECK(has(r, "\"code\":\"erased\"") && has(r, "\"listed\":false") && g.s.slots_used() == 0 && g.hub.changed == changed + 2);
  CHECK(sent(g, 0x0A, 0x20, proto::OP_SET) == 2 && g.s.delete_hits == 2);
  // slot 0 read only after the wait spec 6.12 gives: the erase took 3 s here, so the first read finds it empty
  CHECK(has(r, "\"read\":1") && sent(g, 0x0A, 0x25, proto::OP_GET) == 1 + roles::LIST_EMPTY_RUN + 2);
  // everything erased: word, PIN, keys and coding type unknown until read again; the host reads its word again
  r = g.call(false, "receiver");
  CHECK(has(r, "\"read\":false") && has(r, "\"pin\":{\"managed\":null,\"value\":null,\"unknown\":true}") && g.hub.settings == 1);
  // acknowledged, nothing erased: not_erased once the checks run out
  CHECK(code(g.call(true, "remotes/add", "serial=000222&key=0&counter=1"), "stored"));
  g.s.rx_ack_unapplied = true;
  CHECK(code(g.call(true, "remotes/erase", "what=01&confirm=01"), "started"));
  r = job_end(g, 60000);
  CHECK(has(r, "\"code\":\"not_erased\"") && g.s.slots_used() == 1);
}

// A receiver that answers 0A/31 with one 4-byte entry and 0A/41 with 00: index 0 alone, the coding type not decoded
// (spec 6.5, 6.13); FFFF on a key 33-35 is a value (spec 6.5)
void receiver_keys_short() {
  sim::Fixture rx = sim::receiver();
  for (auto &x : rx.regs) {
    if (x.dev == 0x0A && x.reg == 0x31) x.val0 = {0x5A, 0x17, 0xC3, 0x09};
    if (x.dev == 0x0A && x.reg == 0x41) x.val0 = {0x00};
    if (x.dev == 0x0A && x.reg == 0x34) x.val0 = {0xFF, 0xFF};
  }
  Rig g({}, false, sim::swing(), rx);
  g.call(true, "service", "on=1&confirm=1");
  const Response r = g.call(true, "receiver/read");
  CHECK(has(r, "\"keys\":[{\"reg\":\"31\",\"index\":0,\"state\":\"set\"},{\"reg\":\"32\""));
  CHECK(has(r, "\"coding\":{\"hex\":\"00\",\"decoded\":false}") && !has(r, "Flo"));
  CHECK(has(r, "{\"reg\":\"34\",\"name\":\"Installer key\",\"state\":\"set\"}"));
}

// The receiver policy allows exactly what the pages send (spec 6.2-6.6)
void receiver_policy() {
  const transport::Policy &p = console::receiver_writes();
  auto ok = [&](const Bytes &m) {
    const Bytes f = frame(sim::RX, link::DMP, m);
    return p.check(f.data(), f.size()) == nullptr;
  };
  for (uint8_t reg : {0x25, 0x26, 0x40, 0x10}) CHECK(ok(proto::dmp_set(0x0A, reg, {0x00, 0x00})));
  CHECK(ok(proto::dmp_get(0x0A, 0x10)) && ok(proto::dmp_get(0x0A, 0x40)));
  // 0A/20: exactly the values spec 6.12 gives, one byte
  for (uint8_t v : {0x01, 0x02, 0xFF}) CHECK(ok(proto::dmp_set(0x0A, 0x20, {v})));
  for (uint8_t v : {0x00, 0x03, 0x7F, 0xFE}) CHECK(!ok(proto::dmp_set(0x0A, 0x20, {v})));
  CHECK(!ok(proto::dmp_set(0x0A, 0x20, {0x01, 0x01})) && !ok(proto::dmp_set(0x0A, 0x20, {})) && !ok(proto::dmp_get(0x0A, 0x20)));
  // the keys and certificates: read (reduced to set or unset by the client), never written (spec 6.5)
  for (uint8_t k = 0x31; k <= 0x35; k++) CHECK(!ok(proto::dmp_set(0x0A, k, {0x00})) && ok(proto::dmp_get(0x0A, k)));
  CHECK(!ok(proto::dmp_set(0x0A, 0x41, {0x00})) && !ok(proto::dmp_set(0x04, 0x25, {0x00})));
}

// Reading the PIN needs service mode but does not keep it on; a change does
void receiver_service_idle() {
  console::Options o;
  o.service_ms = 60000;
  Rig g(o);
  g.call(true, "service", "on=1&confirm=1");
  g.run(40000);
  CHECK(has(g.call(true, "receiver/read"), "\"value\":0,") && sent(g, 0x0A, 0x10, proto::OP_GET) == 1);
  g.run(21000);
  CHECK(code(g.call(false, "service"), "off"));
  g.call(true, "service", "on=1&confirm=1");
  g.run(40000);
  CHECK(code(g.call(true, "receiver/bit", "bit=9&on=1"), "set"));
  g.run(21000);
  CHECK(code(g.call(false, "service"), "on"));
}

// A long list comes in pages of 32 rows, by slot
void remotes_paged() {
  Rig g;
  const transport::AllowList memory({}, {{0x0A, 0x25}});
  roles::OxiClient writer(g.hub.wire, sim::RX, memory);
  int stored = 0;
  for (int i = 1; i <= 40; i++)
    writer.store({uint8_t(i), 0x02, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}, uint16_t(i), [&](const roles::Written &w) { stored += !w.error; }, g.t);
  for (int i = 0; i < 60000 && stored < 40; i++) g.step();
  CHECK(stored == 40 && code(g.call(true, "remotes/read"), "started"));
  Response r = job_end(g, 120000);
  CHECK(has(r, "\"code\":\"done\"") && has(r, "\"slots\":1024,\"empty_run\":8,\"total\":41") && has(r, "\"next_slot\":32") && has(r, "{\"slot\":31,"));
  CHECK(!has(r, "{\"slot\":32,") && g.hub.last_rows == 41);
  r = g.call(false, "remotes", "from_slot=32");
  CHECK(has(r, "\"next_slot\":null") && has(r, "{\"slot\":32,\"serial\":\"000220\"") && has(r, "{\"slot\":40,") && !has(r, "{\"slot\":31,"));
  r = g.call(false, "remotes", "from_slot=999");
  CHECK(has(r, "\"next_slot\":null") && has(r, "\"rows\":[]"));
  CHECK(code(g.call(false, "remotes", "from_slot=x"), "args"));
}

// A learn whose learn mode is not confirmed off stores nothing; reports count only in the window (spec 6.4)
void receiver_learn_off() {
  Rig g;
  g.call(true, "service", "on=1&confirm=1");
  g.s.rx_set_budget = 1;  // the arm is taken, learn mode off is refused
  const int sets = sent(g, 0x0A, 0x25, proto::OP_SET);
  CHECK(code(g.call(true, "remotes/learn", "seconds=30"), "started"));
  Response r = job_end(g);
  CHECK(has(r, "\"code\":\"not_stored\"") && has(r, "{\"serial\":\"0A0B0C\"") && has(r, "\"stored\":false"));
  CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == sets && sent(g, 0x0A, 0x26, proto::OP_SET) == 4);
  g.s.rx_set_budget = -1;
  // The receiver may still be in learn mode: no typed store or edit until a session ends confirmed off (spec 6.4)
  CHECK(has(g.call(false, "remotes"), "\"learn_on\":true"));
  CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
  const size_t before = g.sent.size();
  CHECK(code(g.call(true, "remotes/add", "serial=123456&key=0&counter=1"), "learn_on"));
  CHECK(code(g.call(true, "remotes/edit", "slot=0&serial=000101&key=0&counter=9"), "learn_on") && g.sent.size() == before);
  g.s.learn_serial = 0;
  CHECK(code(g.call(true, "remotes/learn", "listen=1&seconds=10"), "started"));
  r = job_end(g, 20000);
  CHECK(has(r, "\"code\":\"timeout\"") && has(r, "\"learn_on\":false"));
  CHECK(code(g.call(true, "remotes/add", "serial=123456&key=0&counter=1"), "stored"));
}

// Remotes from typed fields and edited slots (spec 6.3, 6.7, 9.5), and learning that only lists (spec 6.4): every
// refused input sends nothing; the record bytes are the spec's
void receiver_typed() {
  Rig g;
  CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
  size_t before = g.sent.size();
  CHECK(code(g.call(true, "remotes/add", "serial=123456&key=0&counter=331"), "service_off"));
  CHECK(code(g.call(true, "remotes/edit", "slot=0&serial=000101&key=0&counter=9"), "service_off") && g.sent.size() == before);
  g.call(true, "service", "on=1&confirm=1");
  before = g.sent.size();
  for (const auto &[path, q, c] : std::vector<std::tuple<const char *, const char *, const char *>>{
           {"remotes/add", "serial=zz&key=0&counter=1", "args"},           {"remotes/add", "serial=800001&key=0&counter=1", "args"},
           {"remotes/add", "serial=1234567&key=0&counter=1", "args"},      {"remotes/add", "key=0&counter=1", "args"},
           {"remotes/add", "serial=123456&key=3&cmd=1&counter=1", "args"}, {"remotes/add", "serial=123456&key=0&cmd=1&counter=1", "args"},
           {"remotes/add", "serial=123456&key=2&counter=1", "args"},       {"remotes/add", "serial=123456&key=2&cmd=16&counter=1", "args"},
           {"remotes/add", "serial=123456&key=8&cmd=1&counter=1", "args"}, {"remotes/add", "serial=123456&key=0&counter=65536", "args"},
           {"remotes/add", "serial=123456&key=0", "args"},                 {"remotes/add", "serial=123456&key=0&counter=1&slot=1024", "args"},
           {"remotes/add", "serial=000000&key=0&counter=0", "args"},       {"remotes/add", "serial=123456&key=0&counter=-1", "args"},
           {"remotes/edit", "slot=5&serial=000101&key=0&counter=9", "not_listed"},
           {"remotes/edit", "slot=0&serial=000101&key=2&counter=9", "args"},
           {"remotes/edit", "slot=0&serial=000101&key=0&cmd=3&counter=9", "args"},
           {"remotes/edit", "slot=0&serial=000101&key=1&cmd=3", "args"},
           {"remotes/learn", "listen=2", "args"}})
    CHECK(code(g.call(true, path, q), c));
  CHECK(g.sent.size() == before);
  // First free: the spec's own record, serial 123456, Mode I, counter 331 (spec 6.3); the list lacks it now
  const int changed = g.hub.changed;
  Response r = g.call(true, "remotes/add", "serial=123456&key=0&counter=331");
  CHECK(code(r, "stored") && has(r, "\"slot\":null") && g.hub.changed == changed + 1);
  const Bytes want{0x0A, 0x25, 0xA9, 0x00, 0x0A, 0xFF, 0xFF, 0x56, 0x34, 0x12, 0x00, 0x4B, 0x01, 0x00, 0x00};
  CHECK(Bytes(g.sent.back().begin() + 9, g.sent.back().end() - 2) == want && g.s.slots_used() == 2);
  CHECK(has(g.call(false, "remotes"), "\"listed\":false"));
  // A chosen empty slot: read first, written, read back; the row comes into the list, which stays whole
  CHECK(code(g.call(true, "remotes/read"), "started") && has(job_end(g), "\"listed\":true"));
  before = g.sent.size();
  r = g.call(true, "remotes/add", "serial=000202&key=2&cmd=5&counter=7&slot=10");
  CHECK(code(r, "stored") && has(r, "\"slot\":10") && g.sent.size() == before + 3);
  CHECK(Bytes(g.s.slot(10), g.s.slot(10) + 8) == (Bytes{0x02, 0x02, 0x00, 0x20, 0x07, 0x00, 0x50, 0x00}));
  r = g.call(false, "remotes");
  CHECK(has(r, "\"listed\":true") && has(r, "{\"slot\":10,\"serial\":\"000202\",\"disabled\":false,\"key\":2,\"cmd\":5,\"counter\":7,"));
  // A slot that holds a record: read, nothing written
  before = g.sent.size();
  CHECK(code(g.call(true, "remotes/add", "serial=000303&key=0&counter=1&slot=0"), "slot_used") && g.sent.size() == before + 1);
  // Edit: key, command and counter of a listed record; the same values again write nothing
  r = g.call(true, "remotes/edit", "slot=10&serial=000202&key=4&cmd=9&counter=8");
  CHECK(code(r, "edited") && Bytes(g.s.slot(10), g.s.slot(10) + 8) == (Bytes{0x02, 0x02, 0x00, 0x40, 0x08, 0x00, 0x90, 0x00}));
  CHECK(has(g.call(false, "remotes"), "{\"slot\":10,\"serial\":\"000202\",\"disabled\":false,\"key\":4,\"cmd\":9,\"counter\":8,"));
  const int sets = sent(g, 0x0A, 0x25, proto::OP_SET);
  CHECK(code(g.call(true, "remotes/edit", "slot=10&serial=000202&key=4&cmd=9&counter=8"), "unchanged"));
  CHECK(sent(g, 0x0A, 0x25, proto::OP_SET) == sets);
  // Mode I again, and the edit of a disabled record keeps it disabled (spec 9.5)
  CHECK(code(g.call(true, "remotes/enable", "slot=10&serial=000202&on=0"), "disabled"));
  CHECK(code(g.call(true, "remotes/edit", "slot=10&serial=000202&key=0&counter=9"), "edited"));
  CHECK(Bytes(g.s.slot(10), g.s.slot(10) + 8) == (Bytes{0x02, 0x02, 0x80, 0x00, 0x09, 0x00, 0x00, 0x00}));
  // The dump of the receiver holds its list
  r = g.call(false, "cu/dump", "addr=000A");
  CHECK(has(r, "0A/25[10]: 0202800009000000  # serial 000202, key 0, command 0, counter 9, disabled"));
  // Listen: every remote reported listed, none stored, learn mode confirmed off; then stored from the page
  const size_t stored = g.s.slots_used();
  r = g.call(true, "remotes/learn", "listen=1&seconds=20");
  CHECK(code(r, "started") && has(r, "\"listen\":true"));
  CHECK(code(g.call(true, "remotes/add", "serial=123456&key=0&counter=1"), "job_running"));
  r = job_end(g, 30000);
  CHECK(has(r, "\"code\":\"heard\"") && has(r, "{\"serial\":\"0A0B0C\",\"key\":2,") && has(r, "\"stored\":false"));
  CHECK(!g.s.learning() && g.s.slots_used() == stored && has(r, "\"learn_on\":false"));
  CHECK(code(g.call(true, "remotes/add", "serial=0A0B0C&key=2&cmd=3&counter=16"), "stored"));
  CHECK(has(g.call(false, "remotes"), "\"stored\":true") && g.s.slots_used() == stored + 1);
}

// After a PIN change that ended uncertain the PIN is unknown until it is read: a word read back by a bit write does not
// bring it back (spec 6.5)
void receiver_pin_unknown() {
  Rig g;
  g.call(true, "service", "on=1&confirm=1");
  CHECK(has(g.call(true, "receiver/read"), "\"pin\":{\"managed\":false,\"value\":0,\"unknown\":false}"));
  g.s.rx_set_budget = 1;  // the PIN taken, PIN management refused
  CHECK(code(g.call(true, "receiver/pin", "|value=4321&value2=4321"), "pin_partial"));
  g.s.rx_set_budget = -1;
  CHECK(has(g.call(false, "receiver"), "\"pin\":{\"managed\":null,\"value\":null,\"unknown\":true}"));
  // the pages turned to another receiver and back: the uncertain PIN is still said
  g.s.rx2_present = true;
  g.call(true, "nodes");
  CHECK(code(g.call(true, "receiver/read", "addr=000B"), "ok") && has(g.call(false, "receiver"), "\"unknown\":true"));
  CHECK(code(g.call(true, "receiver/bit", "bit=9&on=1"), "set"));
  Response r = g.call(false, "receiver");
  CHECK(has(r, "\"read\":true") && has(r, "\"value\":null,\"unknown\":true"));
  g.call(true, "service", "on=0");  // a word read without the PIN does not settle it either
  CHECK(has(g.call(true, "receiver/read"), "\"value\":null,\"unknown\":true"));
  g.call(true, "service", "on=1&confirm=1");
  r = g.call(true, "receiver/read");
  CHECK(has(r, "\"pin\":{\"managed\":false,\"value\":4321,\"unknown\":false}"));
  CHECK(code(g.call(true, "receiver/pin", "|value=4321&value2=4321"), "pin_set"));
  CHECK(code(g.call(true, "receiver/pin", "confirm=clear|value=0"), "pin_cleared"));
}

// A user cancel between the remote's report and learn mode off: nothing is stored
void receiver_cancel_after_pick() {
  Rig g;
  g.call(true, "service", "on=1&confirm=1");
  const int sets = sent(g, 0x0A, 0x25, proto::OP_SET);
  CHECK(code(g.call(true, "remotes/learn", "seconds=30"), "started"));
  bool picked = false;
  for (int i = 0; i < 20000 && !picked; i++) {
    g.step();
    const Response r = g.call(false, "remotes");
    if (has(r, "\"reports\":[{") && has(r, "\"running\":true")) {
      picked = true;
      CHECK(code(g.call(true, "remotes/cancel"), "cancelled"));
    }
  }
  const Response r = job_end(g);
  CHECK(picked && has(r, "\"code\":\"cancelled\"") && has(r, "\"stored\":false") && sent(g, 0x0A, 0x25, proto::OP_SET) == sets);
}

// The control-unit pages' job (a section read, the dump): GET cu/menu until it no longer runs
Response cu_job_end(Rig &g, uint32_t max_ms = 60000, const std::string &q = "") {
  Response r;
  for (uint32_t t = 0; t < max_ms; t += 100) {
    r = g.call(false, "cu/menu", q);
    if (!has(r, "\"running\":true")) return r;
    g.run(100);
  }
  CHECK(!"the job ended");
  return r;
}
int dep_sent(const Rig &g, const Bytes &msg) {
  return int(std::count(g.sent.begin(), g.sent.end(), frame(sim::CU, link::DEP, msg)));
}
std::string param_set(Rig &g, int e, const char *reg, const std::string &more) {
  return g.call(true, "cu/param", "dev=04&e=" + std::to_string(e) + "&reg=" + reg + "&" + more).body;
}
bool code_is(const std::string &body, const char *c) { return body.find(std::string("\"code\":\"") + c + "\"") != std::string::npos; }

// Frames we sent to this node
int sent_to(const Rig &g, link::Addr to) {
  return int(std::count_if(g.sent.begin(), g.sent.end(), [&](const Bytes &f) {
    return link::View{f.data(), f.size()}.to().same_node(to);
  }));
}
bool cu_value_of(const Rig &g, uint8_t reg) {
  return std::any_of(g.hub.values.begin(), g.hub.values.end(), [&](const auto &v) { return std::get<0>(v) == reg; });
}

// Menus per node: the control unit's by default, any other node's by its address, each with its own state; a short menu
// has its values read with it (auto=1); writes through the descriptor and the menu's edit flag on any node, never the
// receiver's own registers; the dump per node (spec 4.4-4.6, 5.3, 6.1)
void dev_menus() {
  Rig g;
  g.s.psu_present = g.s.rx2_present = true;
  Response r = g.call(true, "nodes");
  CHECK(code(r, "scanned") && has(r, "\"found\":4") && has(r, "{\"addr\":\"0011\",\"type\":17,\"kind\":\"device\"") &&
        has(r, "\"product\":\"SIM-PSU\""));
  CHECK(code(g.call(true, "cu/menu", "addr=0022"), "unknown_node") && code(g.call(true, "cu/menu", "addr=FFFF"), "unknown_node"));
  CHECK(code(g.call(true, "cu/menu", "addr=11"), "args") && code(g.call(false, "cu/params", "addr=0022&section=0"), "unknown_node"));
  // the control unit without addr and by its address: one menu
  CHECK(code(g.call(true, "cu/menu", "auto=1"), "ok") && has(g.call(false, "cu/menu"), "\"job\":null"));  // 24 entries: no values
  r = g.call(false, "cu/menu", "addr=0003");
  CHECK(has(r, "\"addr\":\"0003\",\"type\":\"04\"") && has(r, "\"dev\":\"04\",\"entries\":24"));
  // showing another node's state sends nothing
  const size_t before = g.sent.size();
  r = g.call(false, "cu/menu", "addr=0011");
  CHECK(has(r, "\"addr\":\"0011\",\"type\":\"11\"") && has(r, "\"read\":false") && g.sent.size() == before);
  // the power supply: its own profile as the menu's data; six entries, their values read with it, one job
  r = g.call(true, "cu/menu", "addr=0011&auto=1");
  CHECK(code(r, "ok") && has(r, "\"dev\":\"11\",\"entries\":6") && has(r, "\"kind\":\"values\",\"running\":true"));
  CHECK(code(g.call(true, "cu/menu"), "in_progress") && code(g.call(true, "cu/menu", "addr=0011"), "job_running"));
  r = cu_job_end(g, 60000, "addr=0011");
  CHECK(has(r, "\"code\":\"complete\"") && has(r, "\"count\":6,\"read\":6"));
  CHECK(has(g.call(false, "cu/menu"), "\"dev\":\"04\",\"entries\":24"));  // the control unit's untouched
  r = g.call(false, "cu/params", "addr=0011&section=0");
  CHECK(has(r, "\"dev\":\"11\"") && has(r, "{\"e\":0,\"reg\":\"02\",\"name\":\"PSU status\",\"flags\":16,\"read\":true,\"writable\":false"));
  CHECK(has(r, "{\"e\":5,\"reg\":\"15\",\"name\":\"Battery type\",\"flags\":48,\"read\":true,\"writable\":true"));
  // no register of another device went to it
  for (const Bytes &f : g.sent) {
    const link::View v{f.data(), f.size()};
    if (v.to().same_node(sim::PSU) && proto::is_dmp(v)) CHECK(proto::dev(v) == 0x00 || proto::dev(v) == 0x11);
  }
  // a write through the editor: service mode, the descriptor's list first, then read back
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&dev=11&e=5&reg=15&value=2").body, "service_off"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&dev=11&e=5&reg=15&value=9").body, "invalid") && g.s.extra_sets == 0);
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&dev=11&e=0&reg=02&value=1").body, "not_writable") && g.s.extra_sets == 0);
  const std::string b = g.call(true, "cu/param", "addr=0011&dev=11&e=5&reg=15&value=2").body;
  CHECK(code_is(b, "set") && has({200, "", b}, "\"read_back\":true,\"match\":true"));
  CHECK(g.s.value_at(sim::PSU, 0x11, 0x15) == Bytes{2} && g.s.extra_sets == 1 && g.s.cu_sets == 0 && !cu_value_of(g, 0x15));
  // the same entry number without addr is the control unit's 04/61, not the power supply's
  CHECK(code_is(param_set(g, 5, "15", "value=2"), "stale") && g.s.extra_sets == 1);
  // the dump of the power supply: identity, menu, registers; no control-unit status or diagnostics
  CHECK(code(g.call(true, "cu/dump", "addr=0011"), "started") && has(cu_job_end(g, 60000, "addr=0011"), "\"code\":\"complete\""));
  r = g.call(false, "cu/dump", "addr=0011");
  CHECK(has(r, "device 11 at 0011") && has(r, "  product: SIM-PSU\n") && has(r, "  11/15 Battery type: ") && !has(r, "diagnostics:"));
  CHECK(has(g.call(false, "cu/dump"), ", control unit 0003\n"));
  // a receiver has no 00/10 menu: its information menu 00/0F (spec 4.6, 6.1), device 00's registers, read only
  r = g.call(true, "cu/menu", "addr=000A&auto=1");
  CHECK(code(r, "ok") && has(r, "\"dev\":\"00\",\"entries\":4") && sent(g, 0, 0x0F, proto::OP_GET) == 1);
  CHECK(has(cu_job_end(g, 60000, "addr=000A"), "\"code\":\"complete\""));
  r = g.call(false, "cu/params", "addr=000A&section=0");
  CHECK(has(r, "{\"e\":0,\"reg\":\"09\",\"name\":\"Product\",\"flags\":16,\"read\":true,\"writable\":false") && has(r, "\"text\":\"SIM-RX\""));
  // the second receiver's lists 00/10, which needs a data byte: a sweep does not read it
  r = g.call(true, "cu/menu", "addr=000B&auto=1");
  CHECK(code(r, "ok") && has(r, "\"dev\":\"00\",\"entries\":4") && has(cu_job_end(g, 60000, "addr=000B"), "\"code\":\"complete\""));
  r = g.call(false, "cu/params", "addr=000B&section=0");
  CHECK(has(r, "{\"e\":3,\"reg\":\"10\",\"name\":\"Menu\",\"flags\":16,\"read\":true,\"writable\":false,\"confirm\":false,\"action\":false,\"no_read\":true"));
  // nothing asks a receiver for 00/10, nor writes device 0A or 00 through the editor
  CHECK(std::none_of(g.sent.begin(), g.sent.end(), [](const Bytes &f) {
    const link::View v{f.data(), f.size()};
    return (v.to().same_node(sim::RX) || v.to().same_node(sim::RX2)) && proto::is_dmp(v) && proto::dev(v) == 0 && proto::reg(v) == 0x10;
  }));
  CHECK(code_is(g.call(true, "cu/param", "addr=000B&dev=00&e=0&reg=09&value=1").body, "not_writable") && g.s.extra_sets == 1);
  CHECK(console::never_written(0x00, 0x0C) && console::never_written(0x04, 0x11) && !console::never_written(0x11, 0x15));
  CHECK(!console::never_written(0x04, 0x81) && console::never_written(0x0A, 0x41) && console::never_written(0x0A, 0x50));
  // and the policy alone refuses it before any frame: a SET of 0A/50 (send radio code, spec 6.2) never goes out
  const char *why = nullptr;
  g.hub.wire.submit(transport::Request::write(sim::RX2, 0x0A, 0x50, {1}), console::cu_writes(),
                    [&](const transport::Result &q) { if (q.event == transport::Result::FAILED) why = q.error; }, g.t);
  g.run(200);
  CHECK(why && sent(g, 0x0A, 0x50, proto::OP_SET) == 0);
  // dev must be the menu's: a request meant for the power supply's menu does not land in the control unit's
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&dev=04&e=5&reg=15&value=2").body, "stale"));
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&e=5&reg=15&value=2").body, "args") && g.s.extra_sets == 1);
  // the host lost its unit and found it again: every node's menu shows stale, none is written
  g.hub.gen++;
  CHECK(code_is(g.call(true, "cu/param", "addr=0011&dev=11&e=5&reg=15&value=1").body, "stale") && g.s.extra_sets == 1);
  CHECK(has(g.call(false, "cu/menu", "addr=0011"), "\"read\":false"));
  CHECK(sent_to(g, sim::RX2) > 0);
}


// Another node's menu state: a device of another kind has no menu (spec 4.6); a WHO answer of another type or a scan
// that misses the node makes what was read of it stale; only a read makes room for a node, a view never does
void dev_state() {
  Rig g;
  g.s.psu_present = g.s.rx2_present = true;
  g.call(true, "nodes");
  auto who = [&](uint8_t e, uint8_t type) {
    const Bytes f = link::make_frame(link::ME, {0x00, e}, link::DMP, {0x00, 0x04, 0x19, 0x01, 0x00, type});
    g.con->tap('<', f.data(), f.size(), g.t);
  };
  // a kind of device with no menu: nothing asked, its dump is its identity
  who(0x30, 0x06);
  size_t n = g.sent.size();
  CHECK(code(g.call(true, "cu/menu", "addr=0030"), "no_device_menu") && g.sent.size() == n);
  CHECK(code(g.call(true, "cu/dump", "addr=0030"), "started") && has(cu_job_end(g, 60000, "addr=0030"), "\"code\":\"no_reply\""));
  CHECK(sent(g, 0, 0x10, proto::OP_GET) == 0 && sent(g, 0, 0x0F, proto::OP_GET) == 0);
  // another type answers at the power supply's address: what was read of it is gone
  CHECK(code(g.call(true, "cu/menu", "addr=0011"), "ok") && has(g.call(false, "cu/menu", "addr=0011"), "\"read\":true"));
  who(0x11, 0x12);
  CHECK(has(g.call(false, "cu/menu", "addr=0011"), "\"type\":\"12\"") && has(g.call(false, "cu/menu", "addr=0011"), "\"read\":false"));
  who(0x11, 0x11);
  CHECK(has(g.call(false, "cu/menu", "addr=0011"), "\"read\":false"));
  // a scan that does not find it
  CHECK(code(g.call(true, "cu/menu", "addr=0011"), "ok"));
  g.s.psu_present = false;
  g.call(true, "nodes", "", 20000);
  g.s.psu_present = true;
  CHECK(has(g.call(false, "cu/menu", "addr=0011"), "\"read\":false"));
  // four nodes' states kept: 0030, 0011, 000B, 0031
  who(0x31, 0x11);
  CHECK(code(g.call(true, "cu/menu", "addr=000B"), "ok") && !code(g.call(true, "cu/menu", "addr=0031", 20000), "ok"));
  // a job on the power supply
  CHECK(code(g.call(true, "cu/menu", "addr=0011&auto=1"), "ok") && has(g.call(false, "cu/menu", "addr=0011"), "\"running\":true"));
  // views while it runs: a node without state shows nothing read, and none goes for it
  who(0x32, 0x11);
  n = g.sent.size();
  CHECK(has(g.call(false, "cu/menu", "addr=0032"), "\"read\":false") && code(g.call(true, "cu/cancel", "addr=0032"), "idle"));
  CHECK(g.sent.size() == n && has(g.call(false, "cu/menu", "addr=000B"), "\"read\":true"));
  CHECK(code(g.call(true, "cu/menu", "addr=0032"), "in_progress"));  // a read waits for room
  CHECK(has(cu_job_end(g, 60000, "addr=0011"), "\"code\":\"complete\""));
  // then the oldest (0030) goes for it
  CHECK(code(g.call(true, "cu/menu", "addr=0032", 20000), "no_reply") && has(g.call(false, "cu/menu", "addr=000B"), "\"read\":true"));
}

// A second receiver: the pages show one receiver at a time, the host's by default; a read or write of another turns them
// to it while nothing of ours runs; what is read of it is not the host's (spec 6.6)
void receiver_second() {
  Rig g;
  g.s.rx2_present = true;
  g.call(true, "nodes");
  CHECK(code(g.call(true, "receiver/read"), "ok") && g.hub.words == 1);
  CHECK(code(g.call(true, "receiver/read", "addr=0022"), "unknown_node") && code(g.call(true, "receiver/read", "addr=0003"), "unknown_node"));
  CHECK(code(g.call(true, "receiver/read", "addr=0B"), "args"));
  // showing the other sends nothing and keeps the one shown
  const size_t n = g.sent.size();
  CHECK(has(g.call(false, "receiver", "addr=000B"), "\"addr\":\"000B\",\"read\":false") && g.sent.size() == n);
  CHECK(has(g.call(false, "remotes", "addr=000B"), "\"addr\":\"000B\",\"job\":null,\"listed\":false"));
  CHECK(has(g.call(false, "receiver"), "\"addr\":\"000A\",\"read\":true"));
  // a refused request leaves the pages on the one shown
  CHECK(code(g.call(true, "receiver/bit", "addr=000B&bit=9&on=1"), "service_off") && has(g.call(false, "receiver"), "\"addr\":\"000A\",\"read\":true"));
  // a list read on the host's receiver: no turning to the other until it ends
  CHECK(code(g.call(true, "remotes/read"), "started") && code(g.call(true, "receiver/read", "addr=000B"), "job_running"));
  CHECK(has(job_end(g), "\"code\":\"done\"") && g.hub.lists == 1);
  Response r = g.call(true, "receiver/read", "addr=000B");
  CHECK(code(r, "ok") && has(r, "\"word\":\"FFFF\"") && g.hub.words == 1 && sent_to(g, sim::RX2) > 0);
  CHECK(has(g.call(false, "receiver", "addr=000B"), "\"read\":true") && has(g.call(false, "remotes"), "\"listed\":false,"));
  g.call(true, "service", "on=1&confirm=1");
  r = g.call(true, "receiver/bit", "addr=000B&bit=9&on=1");
  CHECK(code(r, "set") && g.s.value_at(sim::RX2, 0x0A, 0x40) == (Bytes{0xFD, 0xFF}) && g.s.rx_config_sets == 0);
  CHECK(g.hub.words == 1 && g.hub.last_word == 0xFFFD);
  // back to the host's: read again, from nothing
  CHECK(has(g.call(false, "receiver"), "\"addr\":\"000A\",\"read\":false"));
  CHECK(code(g.call(true, "receiver/read"), "ok") && g.hub.words == 2 && g.s.rx_config_gets >= 2);
}

// Status, identity and positions on request; run commands from the unit's own list, free; 1B/1C and hold-to-run need
// service mode and a confirmation; live events (spec 3.1-3.5, 4.5, 8.1)
void cu_status_commands() {
  Rig g;
  CHECK(has(g.call(false, "cu"), "\"found\":false") && code(g.call(true, "cu/read"), "no_control_unit"));
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  Response r = g.call(false, "cu");
  CHECK(has(r, "\"found\":true,\"addr\":\"0003\"") && has(r, "\"identity\":null") && has(r, "\"status\":null"));
  // no command list read: nothing but the Stop goes
  CHECK(code(g.call(true, "cu/command", "cmd=03"), "no_list") && dep_sent(g, {0x01, 0x82, 0x03, 0x64}) == 0);
  r = g.call(true, "cu/read");
  CHECK(code(r, "ok") && has(r, "\"product\":\"SIM-SWING\"") && has(r, "{\"code\":3,\"name\":\"Open\",\"free\":true}"));
  CHECK(has(r, "\"state\":5,\"state_name\":\"Closed\"") && has(r, "\"battery\":") && has(r, "\"values\":[{\"raw\":0,"));
  CHECK(g.hub.statuses == 1 && g.hub.positions == 2 && sent(g, 0, 0x09, proto::OP_GET) == 1);
  CHECK(code(g.call(true, "cu/read"), "ok") && sent(g, 0, 0x09, proto::OP_GET) == 1);  // identity once
  // a state event from another node is not this unit's
  g.deliver(link::make_frame({0xFF, 0x01}, {0x00, 0x05}, link::DEP, {0x04, 0x02, 0x02, 0, 0, 0, 0, 0}));
  CHECK(has(g.call(false, "cu"), "\"event\":null"));
  // the last diagnostic: an event with a fault code (spec 7.3) or an error or warning state (spec 7.1), kept after
  // ordinary events
  CHECK(has(g.call(false, "cu"), "\"diagnostic\":null"));
  g.deliver(link::make_frame({0xFF, 0x01}, sim::CU, link::DEP, {0x04, 0x02, 0x01, 0x01, 0, 0, 0x03, 0}));
  g.deliver(link::make_frame({0xFF, 0x01}, sim::CU, link::DEP, {0x04, 0x02, 0x05, 0x00, 0, 0, 0x00, 0}));
  r = g.call(false, "cu");
  CHECK(has(r, "\"diagnostic\":{\"state\":1,\"state_name\":\"Stopped\",\"moving\":false,\"cause\":1,") &&
        has(r, "\"flash\":3,\"flash_name\":\"Obstacle, force limiter\"") && has(r, "\"event\":{\"n\":2,\"state\":5,"));
  g.deliver(link::make_frame({0xFF, 0x01}, sim::CU, link::DEP, {0x04, 0x02, 0x97, 0x00, 0, 0, 0x00, 0}));
  CHECK(has(g.call(false, "cu"), "\"diagnostic\":{\"state\":151,\"state_name\":\"Automation blocked\""));
  CHECK(code(g.call(true, "cu/read", "identity=1"), "ok") && sent(g, 0, 0x09, proto::OP_GET) == 2);
  // the unit's list lacks 06; hold-to-run and 1B need service mode and a confirmation bound to the code
  CHECK(code(g.call(true, "cu/command", "cmd=06"), "not_offered") && dep_sent(g, {0x01, 0x82, 0x06, 0x64}) == 0);
  CHECK(code(g.call(true, "cu/command", "cmd=1B"), "service_off") && code(g.call(true, "cu/hold", "action=01&confirm=01"), "service_off"));
  CHECK(code(g.call(true, "cu/command", "cmd=3"), "args") && code(g.call(true, "cu/hold", "action=03&confirm=03"), "args"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "cu/command", "cmd=1B"), "confirm") && code(g.call(true, "cu/command", "cmd=1B&confirm=1C"), "confirm"));
  CHECK(code(g.call(true, "cu/command", "cmd=1B&confirm=1B"), "not_offered") && dep_sent(g, {0x01, 0x82, 0x1B, 0x64}) == 0);
  CHECK(code(g.call(true, "cu/hold", "action=11"), "confirm") && dep_sent(g, {0x01, 0xC1, 0x11, 0x64}) == 0);
  CHECK(code(g.call(true, "cu/hold", "action=11&confirm=11"), "sent") && dep_sent(g, {0x01, 0xC1, 0x11, 0x64}) == 1);
  g.call(true, "service", "on=0");
  // Open, free; its state events show live, then the status read after it
  const int statuses = g.hub.statuses;
  CHECK(code(g.call(true, "cu/command", "cmd=03"), "sent") && dep_sent(g, {0x01, 0x82, 0x03, 0x64}) == 1);
  g.run(1500);
  r = g.call(false, "cu");
  CHECK(has(r, "\"event\":{\"n\":") && has(r, "\"state\":2,\"state_name\":\"Opening\",\"moving\":true,\"cause\":") &&
        has(r, "\"movement\":{\"state\":2"));
  // The page reads again after each new state event: the count tells it one came
  auto ev_n = [](const Response &x) {
    const std::string key = "\"event\":{\"n\":";
    const size_t at = x.body.find(key);
    return at == std::string::npos ? -1L : std::stol(x.body.substr(at + key.size()));
  };
  const long opened = ev_n(r);
  CHECK(g.hub.statuses == statuses + 1);
  CHECK(code(g.call(true, "cu/command", "cmd=02"), "queued"));  // the Stop path
  g.run(1500);
  r = g.call(false, "cu");
  CHECK(g.s.state() != 2 && has(r, "\"state\":1,\"state_name\":\"Stopped\",\"moving\":false,\"cause\":") && ev_n(r) > opened);
  // a silent unit
  g.s.cu_present = false;
  CHECK(code(g.call(true, "cu/read", "", 20000), "no_reply"));
}

// The menu one section at a time: descriptors and values, never a read with side effects; writes validated against the
// descriptor before any frame, only what the menu offers for editing, read back after a refusal too (spec 4.3-4.6, 9.1)
void cu_parameters() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.call(true, "cu/section", "n=0"), "no_menu"));
  Response r = g.call(true, "cu/menu");
  CHECK(code(r, "ok") && has(r, "\"entries\":24") &&
        has(r, "{\"n\":0,\"head\":\"F0\",\"title\":\"Installation\",\"parts\":[{\"reg\":\"F0\",\"name\":\"Installation\"}],\"count\":8,\"read\":0,\"skip\":0}"));
  CHECK(has(r, "{\"n\":2,\"head\":\"F0\",\"title\":\"Installation\",\"parts\":[{\"reg\":\"F0\",\"name\":\"Installation\"}],\"count\":8"));
  CHECK(code(g.call(true, "cu/section", "n=3"), "args"));
  CHECK(code(g.call(true, "cu/section", "n=0"), "started") && g.con->cu_busy());
  CHECK(code(g.call(true, "cu/section", "n=1"), "job_running") && code(g.call(true, "cu/read"), "job_running"));
  r = cu_job_end(g);
  CHECK(has(r, "\"code\":\"complete\"") && has(r, "\"count\":8,\"read\":8") && !g.con->cu_busy());
  r = g.call(false, "cu/params", "section=0");
  CHECK(has(r, "{\"e\":1,\"reg\":\"81\",\"name\":\"Pause time\",\"flags\":49,\"read\":true,\"writable\":true,\"confirm\":false"));
  CHECK(has(r, "\"min\":0,\"max\":250,\"step\":1") && has(r, "\"next\":null") && has(r, "{\"v\":1,\"c\":48,"));  // 8E by index
  CHECK(std::count(g.hub.values.begin(), g.hub.values.end(), std::make_tuple(uint8_t(0x81), -1, Bytes{0x14})) == 1);
  CHECK(code_is(param_set(g, 1, "81", "value=30"), "service_off") && g.s.cu_sets == 0);
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code_is(param_set(g, 8, "12", "value=1"), "not_read"));  // its section is not read yet
  CHECK(code_is(param_set(g, 1, "80", "value=1"), "stale") && code_is(param_set(g, 99, "81", "value=1"), "stale"));
  // refused before any frame: out of range, off the list, by-index position, the value's size
  for (const auto &[e, reg, q, c] : std::vector<std::tuple<int, const char *, const char *, const char *>>{
           {1, "81", "value=251", "invalid"}, {3, "8E", "value=2", "invalid"}, {4, "51", "value=3", "invalid"},
           {2, "31", "value=0", "invalid"}, {1, "81", "value=x", "args"}, {1, "81", "value=30&index=0", "bad_index"},
           {1, "81", "value=30&confirm=31", "confirm"}, {0, "80", "value=256", "invalid"}})
    CHECK(code_is(param_set(g, e, reg, q), c));
  CHECK(g.s.cu_sets == 0);
  std::string b = param_set(g, 1, "81", "value=30");
  CHECK(code_is(b, "set") && has({200, "", b}, "\"read_back\":true,\"match\":true") && g.s.value(4, 0x81) == Bytes{0x1E});
  CHECK(std::count(g.hub.values.begin(), g.hub.values.end(), std::make_tuple(uint8_t(0x81), -1, Bytes{0x1E})) == 1);
  CHECK(code_is(param_set(g, 3, "8E", "value=1"), "set") && g.s.value(4, 0x8E) == Bytes{0x01});
  CHECK(code_is(param_set(g, 4, "51", "value=7"), "set") && g.s.cu_sets == 3);
  // F2 and taken all the same (spec 4.3): refused, with what it reads now
  b = param_set(g, 7, "85", "value=9");
  CHECK(code_is(b, "device_refused") && has({200, "", b}, "\"read_back\":true,\"match\":true") && g.s.cu_sets == 4);
  // indexed (spec 4.4): the index required and within the descriptor's count
  CHECK(code(g.call(true, "cu/section", "n=1"), "started") && has(cu_job_end(g), "\"code\":\"complete\""));
  for (const char *q : {"value=20", "value=20&index=2"}) CHECK(code_is(param_set(g, 10, "24", q), "bad_index"));
  CHECK(code_is(param_set(g, 10, "24", "value=51&index=1"), "invalid") && g.s.cu_sets == 4);
  CHECK(code_is(param_set(g, 10, "24", "value=20&index=1"), "set") && g.s.value(4, 0x24, 1) == Bytes{20});
  CHECK(std::count(g.hub.values.begin(), g.hub.values.end(), std::make_tuple(uint8_t(0x24), 1, Bytes{20})) == 1);
  // not offered for editing: the positions, the closing limit, the configuration string
  for (const auto &[e, reg] : std::vector<std::pair<int, const char *>>{{13, "11"}, {14, "13"}, {15, "03"}})
    CHECK(code_is(param_set(g, e, reg, "value=0&index=0&confirm=0"), "not_writable"));
  CHECK(g.s.cu_sets == 5 && sent(g, 4, 0x13, proto::OP_SET) == 0 && sent(g, 4, 0x11, proto::OP_SET) == 0);
  // a dangerous register asks for the typed value even where it is not written (spec 9.1)
  CHECK(has(g.call(false, "cu/params", "section=1"), "{\"e\":13,\"reg\":\"11\",\"name\":\"Current position\",\"flags\":17,\"read\":true,\"writable\":false,\"confirm\":true"));
  // triggers and dangerous registers: never read; a write needs the typed value again; the menu's edit flag decides
  CHECK(code(g.call(true, "cu/section", "n=2"), "started") && has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(sent(g, 4, 0xB4, proto::OP_GET) == 0 && sent(g, 4, 0x0B, proto::OP_GET) == 0 && sent(g, 4, 0x0C, proto::OP_GET) == 0);
  CHECK(sent(g, 4, 0xB4, proto::OP_INFO) == 1 && sent(g, 4, 0xAA, proto::OP_INFO) == 1 && sent(g, 4, 0xAA, proto::OP_GET) == 0);
  r = g.call(false, "cu/params", "section=2");
  CHECK(has(r, "\"reg\":\"B4\",\"name\":\"Delete maintenance counter\",\"flags\":161,\"read\":true,\"writable\":true,\"confirm\":true"));
  CHECK(code_is(param_set(g, 17, "B4", "value=1"), "confirm") && code_is(param_set(g, 17, "B4", "value=1&confirm=2"), "confirm"));
  // the menu's actions (spec 9.1): written like its other actions, the value typed again; go-to-position never here
  CHECK(has(r, "\"reg\":\"0B\",\"name\":\"Search positions\",\"flags\":161,\"read\":true,\"writable\":true,\"confirm\":true"));
  CHECK(has(r, "\"reg\":\"0A\",\"name\":\"Search BlueBus devices\",\"flags\":161,\"read\":true,\"writable\":true"));
  for (const auto &[e, reg] : std::vector<std::pair<int, const char *>>{{18, "0B"}, {19, "0C"}, {21, "0A"}})
    CHECK(code_is(param_set(g, e, reg, "value=1"), "confirm"));
  CHECK(code_is(param_set(g, 18, "0B", "value=0&confirm=0"), "invalid"));  // a trigger takes 1: no abort, which erases
  CHECK(code_is(param_set(g, 22, "0F", "value=500&confirm=500"), "not_writable"));
  for (uint8_t reg : {0x0A, 0x0B, 0x0C, 0x0F}) CHECK(sent(g, 4, reg, proto::OP_SET) == 0);
  CHECK(g.s.state() == 5 && g.s.delete_hits == 0 && g.s.cu_sets == 5);
  const std::string sa = param_set(g, 21, "0A", "value=1&confirm=1");
  CHECK(!code_is(sa, "not_writable") && !code_is(sa, "confirm") && sent(g, 4, 0x0A, proto::OP_SET) == 1);
  CHECK(has(r, "\"reg\":\"0F\",\"name\":\"Go to position\",\"flags\":49,\"read\":true,\"writable\":false"));
  // an array with no index cannot be addressed: shown, read-only (spec 4.4)
  CHECK(has(r, "\"reg\":\"89\",\"name\":\"Always-close time\",\"flags\":49,\"read\":true,\"writable\":false"));
  CHECK(has(r, "\"read_only\":true,\"indexes\":0") && code_is(param_set(g, 23, "89", "value=5"), "not_writable"));
  // a trigger takes 1 only (spec 5.2), refused before any frame
  CHECK(code_is(param_set(g, 17, "B4", "value=2&confirm=2"), "invalid") && g.s.cu_sets == 6);
  CHECK(code_is(param_set(g, 17, "B4", "value=1&confirm=1"), "not_read_back") && g.s.value(4, 0xB2) == (Bytes{0, 0, 0, 0}));
  // an execute descriptor no safety table names: written once, never read back (spec 4.5)
  CHECK(code_is(param_set(g, 20, "AA", "value=1&confirm=1"), "not_read_back") && sent(g, 4, 0xAA, proto::OP_GET) == 0);
  CHECK(g.s.cu_sets == 8);
  // the host lost its unit and found it again: what was read before is shown stale, not written
  g.hub.gen++;
  r = g.call(false, "cu/params", "section=0");
  CHECK(has(r, "\"stale\":true") && has(r, "{\"e\":1,\"reg\":\"81\",\"name\":\"Pause time\",\"flags\":49,\"read\":true,\"writable\":false"));
  CHECK(code_is(param_set(g, 1, "81", "value=40"), "stale") && g.s.cu_sets == 8);
  r = g.call(false, "cu/menu");
  CHECK(has(r, "\"read\":false") && has(r, "\"entries\":0"));
  CHECK(code(g.call(false, "cu/params", "section=0"), "args"));
}

// A section read again that fails: its entries are no longer read or writable; a dump that failed says so in its header
void cu_failed_reread() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.call(true, "cu/menu"), "ok") && code(g.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(has(g.call(false, "cu/params", "section=0"), "{\"e\":1,\"reg\":\"81\",\"name\":\"Pause time\",\"flags\":49,\"read\":true,\"writable\":true"));
  CHECK(code(g.call(true, "cu/dump"), "started") && has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(g.call(false, "cu/dump").body.find("# the last read did not complete") == std::string::npos);
  g.s.cu_present = false;
  CHECK(code(g.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(g), "\"code\":\"no_reply\""));
  CHECK(has(g.call(false, "cu/params", "section=0"), "{\"e\":0,\"reg\":\"80\",\"name\":\"Automatic close\",\"flags\":49,\"read\":false}"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code_is(param_set(g, 0, "80", "value=1"), "not_read"));
  CHECK(code(g.call(true, "cu/dump"), "started") && has(cu_job_end(g), "\"code\":\"no_reply\""));
  CHECK(g.call(false, "cu/dump").body.find("# the last read did not complete (no_reply)") != std::string::npos);
  // A section read after it does not hide that; a dump still running is a mixed snapshot too
  g.s.cu_present = true;
  CHECK(code(g.call(true, "cu/section", "n=0"), "started") && has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(g.call(false, "cu/dump").body.find("# the last read did not complete (no_reply)") != std::string::npos);
  CHECK(code(g.call(true, "cu/dump"), "started"));
  CHECK(g.call(false, "cu/dump").body.find("# the last read did not complete (running)") != std::string::npos);
  CHECK(has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(g.call(false, "cu/dump").body.find("# the last read did not complete") == std::string::npos);
  // The descriptor reads, its value is refused (spec 4.3): no longer read, nor writable
  sim::Fixture fx = sim::swing();
  Rig h({}, false, fx);
  h.hub.has_cu = true;
  h.hub.cu = sim::CU;
  CHECK(code(h.call(true, "cu/menu"), "ok") && code(h.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(h), "\"code\":\"complete\""));
  for (auto &x : fx.regs)
    if (x.dev == 4 && x.reg == 0x81) x.can_get = false;
  CHECK(code(h.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(h), "\"failed\":1"));
  CHECK(has(h.call(false, "cu/params", "section=0"), "{\"e\":1,\"reg\":\"81\",\"name\":\"Pause time\",\"flags\":49,\"read\":false}"));
}

// The status read after a run command waits behind a running job, it is not skipped (spec 9.2)
void cu_status_after_job() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.call(true, "cu/read"), "ok") && code(g.call(true, "cu/menu"), "ok"));
  CHECK(code(g.call(true, "cu/section", "n=0"), "started"));
  const int statuses = g.hub.statuses;
  CHECK(code(g.call(true, "cu/command", "cmd=03"), "sent"));
  CHECK(has(cu_job_end(g), "\"code\":\"complete\""));
  g.run(2000);
  CHECK(g.hub.statuses == statuses + 1);
}

// The host's own control-unit client and the console's never run at once; commands and the Stop never wait
void cu_two_clients() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  roles::CuClient own(g.hub.wire, roles::read_only());
  g.hub.own_cu = &own;
  CHECK(code(g.call(true, "cu/read"), "ok") && code(g.call(true, "cu/menu"), "ok"));
  g.call(true, "service", "on=1&confirm=1");
  bool done = false;
  own.walk(sim::CU, [&](const roles::Node &) { done = true; }, g.t);
  for (const auto &[path, q] : std::vector<std::pair<const char *, const char *>>{
           {"cu/read", ""}, {"cu/menu", ""}, {"cu/section", "n=0"}, {"cu/dump", ""}, {"cu/diag", "page=log"},
           {"cu/param", "dev=04&e=1&reg=81&value=30"}})
    CHECK(code(g.call(true, path, q), "cu_busy"));
  const int sets = g.s.cu_sets;
  CHECK(code(g.call(true, "cu/command", "cmd=11"), "sent") && code(g.call(true, "cu/command", "cmd=02"), "queued"));
  for (int i = 0; i < 20000 && !done; i++) g.step();
  CHECK(done && code(g.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(g), "\"code\":\"complete\"") && code_is(param_set(g, 1, "81", "value=30"), "set"));
  CHECK(g.s.cu_sets == sets + 1);
  // one operation of ours at a time: a job is refused while a read runs
  auto first = std::make_shared<std::unique_ptr<Response>>();
  Request rd;
  rd.post = true;
  rd.path = "cu/read";
  g.con->handle(rd, [first](Response x) { *first = std::make_unique<Response>(std::move(x)); }, g.t);
  CHECK(code(g.call(true, "cu/section", "n=1"), "in_progress") && code(g.call(true, "cu/diag", "page=log"), "in_progress"));
  for (int i = 0; i < 5000 && !*first; i++) g.step();
  CHECK(*first && code(**first, "ok"));
  // the console's job runs: the host sees it busy
  CHECK(code(g.call(true, "cu/section", "n=1"), "started") && g.con->cu_busy());
  CHECK(code_is(param_set(g, 1, "81", "value=31"), "job_running") && code(g.call(true, "cu/cancel"), "cancelled"));
  Response r = g.call(false, "cu/menu");
  CHECK(has(r, "\"code\":\"cancelled\"") && !has(r, "\"running\":true"));
  g.run(1000);
  CHECK(!g.con->cu_busy() && code(g.call(true, "cu/cancel"), "idle"));
}

// Chapter 8 pages decoded as far as the spec goes, the rest raw; the dump reads everything once, never a secret or a
// read with side effects, and comes as text
void cu_diag_dump() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.call(true, "cu/diag", "page=x"), "args") && code(g.call(false, "cu/dump"), "nothing_read"));
  // the descriptors' extra bytes have no published layout: every field is shown, whatever they hold (spec 8.4, 8.5)
  Response r = g.call(true, "cu/diag", "page=io");
  CHECK(code(r, "ok") && has(r, "{\"key\":\"io.halt\",\"name\":\"Halt (set = OK)\",\"on\":true}") && !has(r, "installed_known"));
  CHECK(has(r, "{\"key\":\"io.stop_type\",\"name\":\"STOP input type\",\"v\":4,\"text\":\"NO\"}") && has(r, "\"desc_hex\":\"00\""));
  CHECK(has(r, "{\"key\":\"io.open_m1\",\"name\":\"Open limit M1\",\"on\":false}") && has(r, "{\"key\":\"io.battery\",\"name\":\"Battery\",\"on\":false}"));
  CHECK(has(r, "{\"key\":\"io.limiter\",\"name\":\"Limiter\",\"v\":0,\"text\":\"OK\"}"));
  // bytes the spec lists without a bit order: raw, by bit number, with the spec's list
  CHECK(!has(r, "Button 1") && has(r, "{\"byte\":1,\"hex\":\"05\",\"bits\":\"FF\",\"spec\":\"Buttons 1-3\"}"));
  CHECK(has(r, "{\"byte\":3,\"hex\":\"04\",\"bits\":\"FC\",\"spec\":\"Encoder state and input M1/M2\"}"));
  CHECK(has(r, "{\"byte\":0,\"hex\":\"01\",\"bits\":\"C0\",\"spec\":null}"));
  r = g.call(true, "cu/diag", "page=hw");
  CHECK(has(r, "{\"word\":3,\"key\":\"hw.bus_current\",\"name\":\"Mean bus current\",\"v\":50,\"scaled\":true}") && has(r, "Temperature") && !has(r, "pct"));
  CHECK(has(r, "{\"word\":1,\"key\":\"hw.pause_time\",\"name\":\"Pause time (s)\",\"v\":20,\"scaled\":false}"));
  r = g.call(true, "cu/diag", "page=log");
  CHECK(has(r, "{\"i\":0,\"v\":3,\"name\":\"Obstacle, force limiter\"}") && has(r, "{\"i\":7,\"v\":0,"));
  r = g.call(true, "cu/diag", "page=bluebus");
  CHECK(has(r, "\"key\":\"bb.photo.0\",\"name\":\"Photo\",\"installed\":true,\"not_working\":false,\"test\":false,\"supported\":true,\"clear\":true"));
  CHECK(has(r, "\"key\":\"bb.photo.1\",\"name\":\"Photo II\",\"installed\":true,\"not_working\":false,\"test\":false,\"supported\":true,\"clear\":false"));
  CHECK(has(r, "\"key\":\"bb.photo_open\",\"name\":\"Photo open\",\"installed\":false,\"not_working\":false,\"clear\":false,\"assumed\":true"));
  // one status per device (spec 8.3): a supported photo by its beam, the rest not installed here
  CHECK(has(r, "\"supported\":true,\"clear\":true,\"status\":\"on\"") && has(r, "\"supported\":true,\"clear\":false,\"status\":\"off\""));
  CHECK(has(r, "\"key\":\"bb.slave\",\"name\":\"Slave motor\",\"installed\":false") && has(r, "\"status\":\"absent\""));
  CHECK(has(g.call(false, "cu/diag"), "\"page\":\"hw\",\"reg\":\"D2\",\"read\":true"));
  const int gets = sent(g, 4, 0x81, proto::OP_GET);
  CHECK(code(g.call(true, "cu/dump"), "started"));
  r = cu_job_end(g, 120000);
  CHECK(has(r, "\"code\":\"complete\"") && has(r, "\"kind\":\"dump\"") && sent(g, 4, 0x81, proto::OP_GET) == gets + 1);
  for (const auto &[d, reg] : std::vector<std::pair<uint8_t, uint8_t>>{{4, 0x0B}, {4, 0x0C}, {4, 0xB4}, {0, 0x13}, {0, 0x14}, {0x0A, 0x10}})
    CHECK(sent(g, d, reg, proto::OP_GET) == 0);
  const Response d = g.call(false, "cu/dump");
  CHECK(d.type.rfind("text/plain", 0) == 0 && has(d, "  product: SIM-SWING\n") && has(d, "  04/81 Pause time: 20 s  # 14\n"));
  CHECK(!has(d, "mac:") && !has(d, "product code:") && has(d, "left out"));  // identifiers stay on the page (00/07, 00/20)
  CHECK(has(d, "live:") && has(d, "  04/11[1] Current position: ") && has(d, "  04/0B: never read (side effects, a trigger or a secret)\n"));
  CHECK(has(d, "  04/DA: 03 00 02 00 00 00 00 00\n") && has(d, "  04/01 status: "));
  CHECK(d.body.find("04/11[1]") > d.body.find("live:") && d.body.find("04/81 ") < d.body.find("live:"));
  // cancelled mid-way: it stops there
  CHECK(code(g.call(true, "cu/dump"), "started"));
  g.run(300);
  CHECK(code(g.call(true, "cu/cancel"), "cancelled"));
  const size_t n = g.sent.size();
  g.run(2000);
  CHECK(g.sent.size() <= n + 1 && has(g.call(false, "cu/menu"), "\"code\":\"cancelled\""));
  // a silent unit ends the job at the first read with no answer
  g.s.cu_present = false;
  CHECK(code(g.call(true, "cu/dump"), "started"));
  r = cu_job_end(g, 120000);
  CHECK(has(r, "\"code\":\"no_reply\"") && has(r, "\"done\":0"));
}

// The console's control-unit policy: run commands and hold-to-run from the tool, SETs of device 04, reads; nothing else
// POST cu/goto (spec 5.2): only where the unit's GET answered, service mode, confirmation, one SET, moved after
void cu_goto() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  Response r = g.call(true, "cu/read");
  CHECK(code(r, "ok") && has(r, "\"goto\":{\"read\":true,\"supported\":true,\"single\":false"));
  CHECK(code(g.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500"), "service_off"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code(g.call(true, "cu/goto", "leaf1=1001&leaf2=500&confirm=1001"), "args"));
  CHECK(code(g.call(true, "cu/goto", "leaf1=500&leaf2=1001&confirm=500"), "args"));
  CHECK(code(g.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=501"), "confirm"));
  CHECK(sent(g, 4, 0x0F, proto::OP_SET) == 0);
  CHECK(code(g.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500"), "confirm"));
  r = g.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500,500");
  CHECK(code(r, "sent") && has(r, "\"sent\":true,\"acked\":true,\"status\":0,\"moved\":true"));
  CHECK(sent(g, 4, 0x0F, proto::OP_SET) == 1);
  {
    Rig f;  // refused (F2), and it may have acted (spec 4.3): the positions are read back
    f.s.goto_refused = true;
    f.hub.has_cu = true;
    f.hub.cu = sim::CU;
    CHECK(code(f.call(true, "cu/read"), "ok"));
    f.call(true, "service", "on=1&confirm=1");
    const int pos = sent(f, 4, 0x11, proto::OP_GET), hub_pos = f.hub.positions;
    CHECK(code(f.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500,500"), "device_refused"));
    f.run(2000);
    CHECK(sent(f, 4, 0x11, proto::OP_GET) > pos && f.hub.positions > hub_pos);
  }
  {
    Rig u;                              // no learned positions: 00 and nothing moves, so moved is false after the window
    u.s.goto_unlearned = true;
    u.hub.has_cu = true;
    u.hub.cu = sim::CU;
    CHECK(code(u.call(true, "cu/read"), "ok"));
    u.call(true, "service", "on=1&confirm=1");
    r = u.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500,500");
    CHECK(code(r, "sent") && has(r, "\"acked\":true,\"status\":0,\"moved\":false"));
  }
  {
    Rig s({}, false, sim::sliding());  // one leaf: leaf 2 must be FFFF
    s.hub.has_cu = true;
    s.hub.cu = sim::CU;
    CHECK(code(s.call(true, "cu/read"), "ok") && has(s.call(false, "cu"), "\"single\":true"));
    s.call(true, "service", "on=1&confirm=1");
    CHECK(code(s.call(true, "cu/goto", "leaf1=500&leaf2=500&confirm=500"), "args"));
    CHECK(sent(s, 4, 0x0F, proto::OP_SET) == 0);
    CHECK(code(s.call(true, "cu/goto", "leaf1=500&leaf2=65535&confirm=500"), "sent"));
  }
  {
    Rig b({}, false, sim::barrier());  // 04/0F answers FD: the page does not offer it and the endpoint refuses
    b.hub.has_cu = true;
    b.hub.cu = sim::CU;
    CHECK(code(b.call(true, "cu/read"), "ok") && has(b.call(false, "cu"), "\"goto\":{\"read\":true,\"supported\":false"));
    b.call(true, "service", "on=1&confirm=1");
    CHECK(code(b.call(true, "cu/goto", "leaf1=500&leaf2=65535&confirm=500"), "goto_unsupported"));
    CHECK(sent(b, 4, 0x0F, proto::OP_SET) == 0);
  }
}

void cu_policy() {
  const transport::Policy &p = console::cu_writes();
  auto ok = [&](uint8_t proto, const Bytes &m) {
    const Bytes f = frame(sim::CU, proto, m);
    return p.check(f.data(), f.size()) == nullptr;
  };
  CHECK(ok(link::DEP, {0x01, 0x82, 0x03, 0x64}) && ok(link::DEP, {0x01, 0xC1, 0x01, 0x64}) && ok(link::DMP, proto::dmp_set(4, 0x81, {1})));
  CHECK(ok(link::DMP, proto::dmp_get(4, 0x81)) && ok(link::DMP, proto::dmp_info(4, 0x0B)));
  CHECK(!ok(link::DEP, {0x0A, 0x82, 0x03, 0x64}) && !ok(link::DEP, {0x01, 0x82, 0x03, 0x00}) && !ok(link::DEP, {0x04, 0x02, 0x01, 0x00, 0x00, 0x00}));
  CHECK(!ok(link::DMP, proto::dmp_set(0, 0x01, {1})) && !ok(link::DMP, proto::dmp_set(0x0A, 0x20, {1})));
  // the editor's SETs on any node (it validates them against the descriptor); nothing of device 0A, which has none
  CHECK(ok(link::DMP, proto::dmp_set(0x11, 0x15, {1})));
  for (uint8_t reg : {0x09, 0x10, 0x20, 0x25, 0x26, 0x30, 0x31, 0x35, 0x40, 0x41, 0x50, 0x51, 0x6F})
    CHECK(!ok(link::DMP, proto::dmp_set(0x0A, reg, {1})));
  CHECK(!ok(link::DMP, proto::dmp_set(0, 0xF0, {1})) && !ok(link::DMP, proto::dmp_set(0, 0x0C, {1})));
  CHECK(!ok(link::DMP, proto::dmp_get(4, 0x0B)) && !ok(link::DMP, proto::dmp_get(0, 0x13)));
  // the menu's actions pass this policy (the editor gates them: menu, service mode, typed value); the positions never
  for (uint8_t reg : {0x0A, 0x0B, 0x0C}) CHECK(ok(link::DMP, proto::dmp_set(4, reg, {1})));
  for (uint8_t reg : {0x11, 0x13}) CHECK(!ok(link::DMP, proto::dmp_set(4, reg, {0, 0, 0, 1})));
  // 04/0F only through cu/goto, and only in the shape spec 5.2 gives
  CHECK(ok(link::DMP, proto::dmp_set(4, 0x0F, {0x00, 0x00, 0x01, 0xF4, 0x01, 0xF4})));
  CHECK(ok(link::DMP, proto::dmp_set(4, 0x0F, {0x00, 0x00, 0x01, 0xF4, 0xFF, 0xFF})));
  CHECK(!ok(link::DMP, proto::dmp_set(4, 0x0F, {0x01, 0x00, 0x01, 0xF4, 0x01, 0xF4})));
  CHECK(!ok(link::DMP, proto::dmp_set(4, 0x0F, {0x00, 0x01, 0x01, 0xF4, 0x01, 0xF4})));
  CHECK(!ok(link::DMP, proto::dmp_set(4, 0x0F, {0x00, 0x00, 0x03, 0xE9, 0x01, 0xF4})));
  CHECK(!ok(link::DMP, proto::dmp_set(4, 0x0F, {0x00, 0x00, 0x01, 0xF4})));
  CHECK(!ok(link::DMP, proto::dmp_set(4, 0x0F, {1})));
  CHECK(!ok(link::DMP, proto::dmp_request(4, 0x0F, proto::OP_SET, 1, {0x00, 0x00, 0x01, 0xF4, 0x01, 0xF4})));
  CHECK(!ok(link::DMP, proto::dmp_set_index(4, 0x11, 0, {0, 0})) && !ok(link::DMP, proto::dmp_set_index(4, 0x13, 0, {0, 0})));
  // and the floor stays under it
  const Bytes f = frame(sim::CU, link::DMP, proto::dmp_set_index(4, 0x13, 0, {0, 0}));
  CHECK(proto::never_send(f.data(), f.size(), p.lifts_protected()));
}

// Pages shorter than their layout are not decoded; an empty one decodes to nothing; the unit's own text is escaped in the
// The power supply page (spec 5.3): its registers read on request, the trigger 08 never; decoded by the spec's lists or
// the descriptor, 12 and 13 raw. The self-test (spec 5.2): service mode and confirm=DE before any frame, one SET with no
// data, the result on the selftest page.
void psu_selftest() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  g.s.psu_present = true;
  CHECK(code(g.call(true, "cu/psu"), "args") && code(g.call(true, "cu/psu", "addr=0011"), "unknown_node"));
  CHECK(code(g.call(true, "nodes"), "scanned"));
  CHECK(code(g.call(true, "cu/psu", "addr=000A"), "not_psu"));
  Response r = g.call(false, "cu/psu", "addr=0011");
  const size_t before = g.sent.size();
  CHECK(code(r, "ok") && has(r, "{\"reg\":\"02\",\"name\":\"PSU status\",\"read\":false}") && g.sent.size() == before);
  r = g.call(true, "cu/psu", "addr=0011");
  CHECK(code(r, "ok") && has(r, "{\"reg\":\"02\",\"name\":\"PSU status\",\"read\":true,") && has(r, "\"hex\":\"03\",\"text\":\"Charged\",\"list\":3"));
  CHECK(has(r, "\"hex\":\"01\",\"text\":\"PSS124\",\"list\":1") && has(r, "\"hex\":\"0D7A0CE4\",\"text\":null"));
  CHECK(has(r, "\"hex\":\"0017\",\"text\":null") && has(r, "\"hex\":\"003C\",\"text\":\"60\""));
  CHECK(!has(r, "\"reg\":\"08\"") && sent(g, 0x11, 0x08, proto::OP_GET) == 0 && sent(g, 0x11, 0x08, proto::OP_INFO) == 0);
  CHECK(sent(g, 0x11, 0x12, proto::OP_GET) == 1 && g.s.extra_sets == 0);
  CHECK(has(g.call(false, "cu/psu", "addr=0011"), "\"text\":\"Charged\""));
  // 11/11 is never written, whatever a menu offers (spec 5.3)
  CHECK(console::never_written(0x11, 0x11) && console::never_written(0x04, 0xDE) && !console::never_written(0x11, 0x15));
  // the self-test
  r = g.call(true, "cu/diag", "page=selftest");
  CHECK(code(r, "ok") && has(r, "\"page\":\"selftest\",\"reg\":\"DE\",\"read\":true") && has(r, "\"result\":0,\"name\":\"Not run\""));
  CHECK(code(g.call(true, "cu/selftest", "confirm=DE"), "service_off"));
  g.call(true, "service", "on=1&confirm=1");
  const size_t before2 = g.sent.size();
  CHECK(code(g.call(true, "cu/selftest"), "confirm") && code(g.call(true, "cu/selftest", "confirm=de"), "confirm"));
  CHECK(g.sent.size() == before2 && g.s.selftest_starts == 0);
  r = g.call(true, "cu/selftest", "confirm=DE");
  CHECK(code(r, "started") && g.s.selftest_starts == 1 && sent(g, 0x04, 0xDE, proto::OP_SET) == 1);
  for (const Bytes &f : g.sent) {
    const link::View v{f.data(), f.size()};
    if (proto::is_dmp(v) && proto::reg(v) == 0xDE && proto::op(v) == proto::OP_SET) CHECK(proto::data_len(v) == 0);
  }
  g.run(200);
  CHECK(has(g.call(true, "cu/diag", "page=selftest"), "\"result\":1,\"name\":\"Measuring\""));
  g.run(2000);
  CHECK(has(g.call(true, "cu/diag", "page=selftest"), "\"result\":2,\"name\":\"Passed\""));
  // the policy: a 04/DE SET only with no data
  const transport::Policy &p = console::cu_writes();
  const Bytes ok = frame(sim::CU, link::DMP, proto::dmp_set(0x04, 0xDE, {})), bad = frame(sim::CU, link::DMP, proto::dmp_set(0x04, 0xDE, {0x01}));
  CHECK(!p.check(ok.data(), ok.size()) && p.check(bad.data(), bad.size()));
}

// MC800 CHA00b (spec 4.2, 4.5, 5.2): a value whose GET answers end one too high still reads by its descriptor size;
// 04/DE's INFO answers F2, its GET 2 bytes, shown per stage and not decoded
void mc800_quirks() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  g.s.end_plus_one = 0x80;
  g.s.mc800_selftest = true;
  CHECK(code(g.call(true, "cu/menu"), "ok") && code(g.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(g), "\"code\":\"complete\""));
  CHECK(has(g.call(false, "cu/params", "section=0"), "{\"e\":0,\"reg\":\"80\",\"name\":\"Automatic close\",\"flags\":49,\"read\":true,"));
  Response r = g.call(true, "cu/diag", "page=selftest");
  CHECK(code(r, "ok") && has(r, "\"stages\":[0,0]") && sent(g, 0x04, 0xDE, proto::OP_GET) == 1);
}

// spec 8.3's reduction to one status per device, rule by rule; spec 8.5's converter words on HO7124 only (spec 5.1)
void diag_decoding() {
  sim::Fixture fx = sim::swing_ho7124();
  Bytes d0(27, 0);
  d0[0] = 0x08;   // phototest failed
  d0[2] = 0x87;   // Photo, Photo II, Photo 1
  d0[3] = 0x81;   // FTA
  d0[4] = 0x83;   // CMD 1, CMD 2
  d0[5] = 0x81;   // slave
  d0[6] = 0x02;   // Photo II not working
  d0[8] = 0x02;   // CMD 2 not working
  d0[10] = 0x04;  // Photo 1 phototest running
  d0[11] = 0x7E;  // Photo not supported: no beam state
  d0[17] = 0x03;  // slave open
  d0[19] = 0x01;
  d0[21] = 0x01;  // CMD 1 count
  Bytes d2(28, 0);
  d2[10] = 0x08;  // word 5: 2048 of 4095
  d2[2] = 0x00, d2[3] = 0x14;
  for (auto &r : fx.regs) {
    if (r.dev == 4 && r.reg == 0xD0) r.val0 = d0;
    if (r.dev == 4 && r.reg == 0xD2) r.val0 = d2;
  }
  Rig g({}, false, fx);
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  Response r = g.call(true, "cu/diag", "page=bluebus");
  auto status = [&r](const char *key, const char *st) {
    const size_t at = r.body.find(std::string("\"key\":\"") + key + "\"");
    const size_t end = r.body.find('}', at);
    return at != std::string::npos && r.body.substr(at, end - at).find(std::string("\"status\":\"") + st + "\"") != std::string::npos;
  };
  CHECK(status("bb.photo.0", "unreported") && status("bb.photo.1", "not_working") && status("bb.photo.2", "error"));
  CHECK(status("bb.photo.3", "absent") && status("bb.edge.0", "off") && status("bb.cmd.0", "on") && status("bb.cmd.1", "not_working"));
  CHECK(status("bb.slave", "state") && has(r, "\"state\":3,\"state_key\":\"bb.slave_state.3\",\"state_name\":\"Open\""));
  // not recognised yet: the converter words are not decoded
  r = g.call(true, "cu/diag", "page=hw");
  CHECK(code(r, "ok") && !has(r, "converter"));
  CHECK(code(g.call(true, "cu/read", "identity=1"), "ok"));
  r = g.call(true, "cu/diag", "page=hw");
  CHECK(has(r, "\"word\":5,\"key\":\"hw.torque_m1\",\"name\":\"Torque M1\",\"v\":2048,\"scaled\":true,\"converter\":true,\"pct\":50}"));
  CHECK(has(r, "\"word\":9,") && has(r, "\"word\":3,\"key\":\"hw.bus_current\",\"name\":\"Mean bus current\",\"v\":0,\"scaled\":true}"));
  // all in stand-by: every installed device says so first
  for (auto &x : fx.regs)
    if (x.dev == 4 && x.reg == 0xD0) x.val0[1] = 0x10;
  Rig g2({}, false, fx);
  g2.hub.has_cu = true;
  g2.hub.cu = sim::CU;
  r = g2.call(true, "cu/diag", "page=bluebus");
  CHECK(status("bb.photo.1", "standby") && status("bb.slave", "standby") && status("bb.photo.3", "absent"));
}

// JSON and the dump (spec 4.5, 8.3-8.5)
void cu_odd_pages() {
  Rig g({}, false, sim::barrier());
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  CHECK(code(g.call(true, "cu/diag", "page=io"), "ok") && has(g.call(false, "cu/diag"), "\"page\":\"io\",\"reg\":\"D1\",\"read\":true"));
  Response r = g.call(false, "cu/diag");
  CHECK(has(r, "\"hex\":\"FFFFFFFFFFFFFFFFFFFFFFFFFF\",\"desc_hex\":\"\",\"short\":true"));
  r = g.call(true, "cu/diag", "page=bluebus");
  CHECK(code(r, "ok") && has(r, "\"short\":true") && !has(r, "devices"));
  r = g.call(true, "cu/diag", "page=hw");
  CHECK(code(r, "ok") && has(r, "\"hex\":\"\",\"desc_hex\":\"\",\"fields\":[],\"undecoded\":[]"));
  CHECK(code(g.call(true, "cu/menu"), "ok") && code(g.call(true, "cu/section", "n=0"), "started"));
  CHECK(has(cu_job_end(g), "\"code\":\"complete\""));
  r = g.call(false, "cu/params", "section=0");
  const std::string label = "A\\\\xFF\\\\xC3\\\\x0A04/81: \\\"x";  // A\xFF\xC3\x0A04/81: "x, escaped once more for JSON
  CHECK(has(r, "\"text\":\"" + label + "\"") && has(r, "\"l\":\"" + label + "\""));
  CHECK(std::all_of(r.body.begin(), r.body.end(), [](char c) { return uint8_t(c) >= 0x20 && uint8_t(c) < 0x80; }));
  // a format not written, offered for editing by the menu: shown read-only, refused before any frame
  CHECK(has(r, "\"reg\":\"8D\",\"name\":\"Stand-by time\",\"flags\":49,\"read\":true,\"writable\":false"));
  CHECK(has(r, "\"text\":\"-2\"") && has(r, "\"unit\":5,\"unit_name\":"));
  g.call(true, "service", "on=1&confirm=1");
  CHECK(code_is(param_set(g, 8, "8D", "value=1"), "not_writable") && g.s.cu_sets == 0);
  CHECK(code(g.call(true, "cu/dump"), "started") && has(cu_job_end(g, 120000), "\"code\":\"complete\""));
  const Response d = g.call(false, "cu/dump");
  CHECK(has(d, "  04/06 Function mode: A\\xFF\\xC3\\x0A04/81: \"x  # 01\n") && !has(d, "\n04/81"));
  CHECK(std::all_of(d.body.begin(), d.body.end(), [](char c) { return uint8_t(c) < 0x80; }));
}

// The host's connection count moves while a read runs: what the read brings back is not kept, nor handed to the host
void cu_count_moves() {
  Rig g;
  g.hub.has_cu = true;
  g.hub.cu = sim::CU;
  auto start = [&g](const char *path) {
    auto got = std::make_shared<std::unique_ptr<Response>>();
    Request rq;
    rq.post = true;
    rq.path = path;
    g.con->handle(rq, [got](Response x) { *got = std::make_unique<Response>(std::move(x)); }, g.t);
    return got;
  };
  auto menu = start("cu/menu");
  g.run(2);
  g.hub.gen++;
  for (int i = 0; i < 5000 && !*menu; i++) g.step();
  CHECK(*menu && code(**menu, "stale") && has(g.call(false, "cu/menu"), "\"read\":false"));
  auto read = start("cu/read");
  g.run(2);
  g.hub.gen++;
  CHECK(has(g.call(false, "cu"), "\"identity\":null"));  // a page's poll in between: the state starts over
  for (int i = 0; i < 20000 && !*read; i++) g.step();
  CHECK(*read && has(g.call(false, "cu"), "\"identity\":null,\"commands\":[],\"status\":null"));
  CHECK(g.hub.statuses == 0 && g.hub.positions == 0);
  // the same with no poll in between
  read = start("cu/read");
  g.run(2);
  g.hub.gen++;
  for (int i = 0; i < 20000 && !*read; i++) g.step();
  CHECK(*read && g.hub.statuses == 0 && has(g.call(false, "cu"), "\"status\":null"));
  // and a section read: its menu and values stay with the old count, the host gets none of them
  CHECK(code(g.call(true, "cu/menu"), "ok") && code(g.call(true, "cu/section", "n=0"), "started"));
  g.run(50);
  g.hub.gen++;
  const size_t values = g.hub.values.size();
  CHECK(has(cu_job_end(g), "\"entries\":0"));  // the job over, its menu goes
  CHECK(g.hub.values.size() == values);
  // a job runs when the count moves: a command is refused (the list may be another unit's), the job ends there
  CHECK(code(g.call(true, "cu/read"), "ok") && code(g.call(true, "cu/menu"), "ok") && code(g.call(true, "cu/section", "n=0"), "started"));
  g.hub.gen++;
  const size_t n = g.sent.size();
  CHECK(code(g.call(true, "cu/command", "cmd=03"), "stale") && dep_sent(g, {0x01, 0x82, 0x03, 0x64}) == 0);
  CHECK(code(g.call(true, "cu/command", "cmd=02"), "queued"));  // the Stop stays free
  for (int i = 0; i < 5000 && g.con->cu_busy(); i++) g.step();
  // at most the register already asked for (its descriptor and value); 04/01 is the Stop's own status read
  const auto reads = std::count_if(g.sent.begin() + long(n), g.sent.end(), [](const Bytes &f) {
    const link::View v{f.data(), f.size()};
    return proto::is_dmp(v) && proto::reg(v) != 0x01;
  });
  CHECK(!g.con->cu_busy() && reads <= 2 && g.hub.values.size() == values);
  Response r;
  // the status read after a command keeps the count of when the command went: a page's poll in between does not adopt it
  CHECK(code(g.call(true, "cu/read"), "ok"));
  const int statuses = g.hub.statuses;
  auto cmd = std::make_shared<std::unique_ptr<Response>>();
  Request rq;
  rq.post = true;
  rq.path = "cu/command";
  rq.parse_query("cmd=03");
  g.con->handle(rq, [cmd](Response x) { *cmd = std::make_unique<Response>(std::move(x)); }, g.t);
  g.hub.gen++;
  g.call(false, "cu");
  for (int i = 0; i < 5000 && !*cmd; i++) g.step();
  g.run(1500);
  CHECK(*cmd && code(**cmd, "sent") && g.hub.statuses == statuses && has(g.call(false, "cu"), "\"status\":null"));
  // what was read under the old count or another node is shown, marked stale, not hidden
  CHECK(code(g.call(true, "cu/read"), "ok") && code(g.call(true, "cu/diag", "page=log"), "ok") && has(g.call(false, "cu/diag"), "\"stale\":false,"));
  CHECK(g.call(false, "cu/dump").body.rfind("# Gate Console dump", 0) == 0);
  g.hub.cu = {0x00, 0x04};
  r = g.call(false, "cu/diag");
  CHECK(has(r, "\"stale\":true,") && has(r, "\"page\":\"log\",\"reg\":\"DA\",\"read\":true"));
  g.hub.cu = sim::CU;
  g.hub.gen++;
  CHECK(has(g.call(false, "cu/diag"), "\"stale\":true,") && g.call(false, "cu/dump").body.rfind("# stale: ", 0) == 0);
}

// A console that goes away withdraws what it left on the bus: no callback into it later.
void teardown() {
  Rig g({}, true);
  g.call(true, "service", "on=1&confirm=1");
  Request slow;
  slow.post = true;
  slow.path = "raw";
  slow.parse_query("hex=FFFF 5090 08 0004990000&collect=1&wait_ms=1000");
  int replies = 0;
  g.con->handle(slow, [&](Response) { replies++; }, g.t);
  g.run(5);
  g.con.reset();
  CHECK(replies == 1);
  g.hub.wire.set_tap(nullptr);
  for (int i = 0; i < 2000; i++) {
    g.t++;
    g.hub.wire.tick(g.t);
  }
}

// The settings rules (settings.h): Wi-Fi, access point password, LAN login, fallback only with a changed password, a
// bad record as the first boot, an invalid login replacement fails closed.
void settings_rules() {
  using namespace console::rules;
  CHECK(ssid_ok("a") && ssid_ok(std::string(32, 'x')) && !ssid_ok("") && !ssid_ok(std::string(33, 'x')));
  CHECK(!ssid_ok(std::string("a\0b", 3)));
  CHECK(psk_ok("") && psk_ok("12345678") && psk_ok(std::string(63, 'p')) && psk_ok(std::string(64, 'a')));
  CHECK(!psk_ok("1234567") && !psk_ok(std::string(64, 'g')) && !psk_ok(std::string(65, 'a')) && !psk_ok("1234567\n"));
  CHECK(!psk_ok("caf\xc3\xa9" "1234"));
  CHECK(ap_password_ok("gate_admin") && !ap_password_ok("") && !ap_password_ok("short") && !ap_password_ok(std::string(64, 'a')));
  CHECK(!ap_password_ok(std::string(64, 'a')) && !ap_password_ok("gate\tadmin"));
  CHECK(login_ok("admin", "x") && login_ok(std::string(32, 'u'), std::string(64, 'p')) && login_ok("\xc5\x82ukasz", "has:colon"));
  CHECK(!login_ok("", "x") && !login_ok("u", "") && !login_ok("a:b", "x") && !login_ok(std::string(33, 'u'), "x"));
  CHECK(!login_ok("u", std::string(65, 'p')) && !login_ok("u\n", "x") && !login_ok("u", std::string("a\0b", 3)) && !login_ok("u", "\x7f"));

  console::Settings s("gate_admin", "yuser", "ypass");
  std::string u, p;
  CHECK(s.ap_default() && s.ap_password() == "gate_admin" && !s.fallback() && !s.joined() && s.language().empty());
  CHECK(s.login(u, p) && u == "yuser" && p == "ypass");
  // Fallback needs another password; the default again turns it off
  CHECK(s.set_fallback(true) && std::string(s.set_fallback(true)) == "ap_default" && !s.fallback());
  CHECK(s.set_fallback(false) == nullptr);
  CHECK(s.set_ap_password("short") && s.ap_default());
  CHECK(!s.set_ap_password("another-one") && !s.ap_default() && s.ap_password() == "another-one");
  CHECK(!s.set_fallback(true) && s.fallback());
  CHECK(!s.set_ap_password("gate_admin") && s.ap_default() && !s.fallback());
  // The login: replaced as a pair; an invalid replacement leaves no login at all
  CHECK(!s.set_login("owner", "secret") && s.login(u, p) && u == "owner" && p == "secret");
  CHECK(s.set_login("owner", "") && !s.login(u, p));
  CHECK(!s.set_login("owner", "secret2") && s.login(u, p) && p == "secret2");
  s.clear_login();
  CHECK(!s.login(u, p));
  // Language: one of those built in, or the browser's
  CHECK(!s.set_language("pl", {"en", "pl"}) && s.language() == "pl" && s.set_language("de", {"en", "pl"}) && s.language() == "pl");
  CHECK(!s.set_language("", {"en"}) && s.language().empty());
  // A record round trip; a bad one is the first boot
  CHECK(!s.set_ap_password("another-one") && !s.set_fallback(true) && !s.set_login("owner", "pw"));
  s.set_joined();
  console::Record rec = s.record();
  console::Settings t("gate_admin", "", "");
  CHECK(!t.login(u, p));
  CHECK(t.load(rec) && t.fallback() && t.joined() && t.ap_password() == "another-one" && t.login(u, p) && u == "owner");
  for (int bad = 0; bad < 6; bad++) {
    console::Record b = rec;
    if (bad == 0) b.version = 2;
    if (bad == 1) memset(b.user, 'x', sizeof b.user);  // not terminated
    if (bad == 2) strcpy(b.ap_password, "short");
    if (bad == 3) strcpy(b.user, "a:b");
    if (bad == 4) b.login = 7;
    if (bad == 5) b.fallback = 2;
    CHECK(!t.load(b) && t.ap_default() && !t.fallback() && !t.joined() && !t.login(u, p));
  }
  // The access point rules: wanted by a window, or with no network saved unless joined with the default password
  using console::ap::wanted;
  CHECK(wanted(true, false, true, true, true) && wanted(false, true, true, true, true));
  CHECK(wanted(false, false, false, false, true) && wanted(false, false, false, true, false));
  CHECK(!wanted(false, false, false, true, true) && !wanted(false, false, true, false, false));
  using console::ap::rejoin;
  using R = console::ap::Rejoin;
  CHECK(rejoin(true, 0) == R::WAIT && rejoin(true, 4999) == R::WAIT && rejoin(true, 5000) == R::KEEP);
  CHECK(rejoin(false, 59999) == R::WAIT && rejoin(false, 60000) == R::RESTORE && rejoin(true, 60000) == R::KEEP);
  // Joined is marked only once no network is being tried: the tried one is saved first
  using console::ap::mark_joined;
  CHECK(mark_joined(true, false, false) && !mark_joined(true, true, false) && !mark_joined(true, false, true));
  CHECK(!mark_joined(false, false, false));
  // A stored fallback with the default password (a new YAML default) is off
  console::Settings y("another-one", "", "");
  CHECK(y.load(rec) && y.ap_default() && !y.fallback());
}

// The button's hold table (button.h): every boundary, the release action, a button held at boot, the LED at rest.
void button_rules() {
  using namespace console::button;
  CHECK(held(0).led == Led::REST && held(4999).release == Action::NONE && held(4999).led == Led::REST);
  CHECK(held(5000).led == Led::SOLID && held(5000).release == Action::TEMPORARY_AP);
  CHECK(held(9999).release == Action::TEMPORARY_AP && held(9999).led == Led::SOLID);
  CHECK(held(10000).led == Led::FAST_BLINK && held(10000).release == Action::FACTORY_RESET);
  CHECK(held(30000).release == Action::FACTORY_RESET && held(30000).led == Led::FAST_BLINK);
  CHECK(held(30001).led == Led::OFF && held(30001).release == Action::NONE && held(600000).release == Action::NONE);
  // Held while the unit starts (a strap pin): nothing, whatever the duration, until released
  CHECK(held(5000, true).led == Led::REST && held(5000, true).release == Action::NONE);
  CHECK(held(600000, true).release == Action::NONE);
  CHECK(rest(true, true) == Led::SOLID && rest(false, true) == Led::OFF && rest(false, false) == Led::SLOW_BLINK);
  // Debounced, timed by the edges: a release seen at 9990 ms but confirmed by a tick 50 ms late is 9.99 s, not 10.04 s
  Debounce b;
  b.start(false, 0);
  uint32_t ms = 0;
  CHECK(!b.feed(true, 0, 30, ms) && !b.feed(true, 29, 30, ms) && !b.down && !b.feed(true, 30, 30, ms) && b.down);
  CHECK(!b.feed(false, 9990, 30, ms) && b.down && b.feed(false, 10040, 30, ms) && !b.down && ms == 9990);
  CHECK(held(ms).release == Action::TEMPORARY_AP);
  // a bounce shorter than the debounce changes nothing
  CHECK(!b.feed(true, 20000, 30, ms) && !b.feed(false, 20010, 30, ms) && !b.feed(false, 20100, 30, ms) && !b.down);
}

// The Device tab's API on a fake network: no password in any answer, every write needs service mode, the rules.
struct FakeNet : console::Net {
  console::Settings s{"gate_admin", "", ""};
  View v;
  std::vector<Change> changes;
  std::string ssid, psk;
  int resets{0};
  console::Settings &settings() override { return s; }
  View view() const override { return v; }
  void changed(Change c) override { changes.push_back(c); }
  void save_wifi(const std::string &a, const std::string &b) override {
    ssid = a;
    psk = b;
  }
  void factory_reset() override { resets++; }
};

void settings_api() {
  {
    Rig g;
    CHECK(code(g.call(false, "settings"), "ok") && has(g.call(false, "settings"), "\"managed\":false"));
    CHECK(code(g.call(true, "settings/ap", "|password=12345678"), "not_managed"));
    CHECK(has(g.call(false, "info"), "\"managed\":false"));
  }
  FakeNet net;
  net.v.networks = {{"Home \"5G\"", -60, true}, {"Open", -80, false}};
  console::Options o;
  o.net = &net;
  o.languages = {"en", "pl"};
  Rig g(o);
  Response r = g.call(false, "settings");
  CHECK(code(r, "ok") && has(r, "\"managed\":true") && has(r, "\"ap_default\":true") && has(r, "\"first_boot\":true"));
  CHECK(has(r, "{\"ssid\":\"Home \\\"5G\\\"\",\"rssi\":-60,\"lock\":true}") && has(r, "\"lan_login\":false"));
  CHECK(has(g.call(false, "info"), "\"ap_warn\":true") && has(g.call(false, "info"), "\"first_boot\":true") &&
        has(g.call(false, "info"), "\"setup\":true"));
  // Every write needs service mode, and changes nothing without it
  for (const char *q : {"wifi?ssid=Home|psk=12345678", "login?user=u|password=p", "ap?|password=12345678", "fallback?on=0",
                        "language?lang=pl", "reset?confirm=reset"}) {
    const std::string path = std::string("settings/") + std::string(q).substr(0, std::string(q).find('?'));
    CHECK(code(g.call(true, path.c_str(), std::string(q).substr(std::string(q).find('?') + 1)), "service_off"));
  }
  CHECK(net.changes.empty() && net.ssid.empty() && !net.resets && net.s.ap_default());
  CHECK(!g.con->service_on(g.t));
  CHECK(code(g.call(true, "service", "on=1&confirm=1"), "on") && g.con->service_on(g.t));
  CHECK(!g.con->service_on(g.t + 30u * 60u * 1000u));
  CHECK(code(g.call(true, "settings/wifi", "ssid=|psk=12345678"), "args") && code(g.call(true, "settings/wifi", "ssid=Home|psk=short"), "args"));
  // The refusal names what is wrong: the network name, the password's length, a missing argument
  CHECK(has(g.call(true, "settings/wifi", "ssid=|psk=12345678"), "ssid: the network name, 1-32 bytes"));
  CHECK(has(g.call(true, "settings/wifi", "ssid=Home|psk=1234567"), "psk: 8-63 printable characters"));
  CHECK(has(g.call(true, "settings/language"), "lang: missing"));
  CHECK(has(g.call(true, "settings/language", "lang=de"), "lang: not a language of this build"));
  CHECK(code(g.call(true, "settings/wifi", "ssid=Home&psk=sekret-wifi"), "secret_in_query") && net.ssid.empty());
  CHECK(code(g.call(true, "settings/ap", "password=sekret-ap-pw"), "secret_in_query"));
  CHECK(code(g.call(true, "settings/login", "user=owner&password=sekret-login"), "secret_in_query") && net.changes.empty());
  CHECK(code(g.call(true, "settings/wifi", "ssid=Home|psk=sekret-wifi"), "accepted") && net.ssid == "Home" && net.psk == "sekret-wifi");
  CHECK(code(g.call(true, "settings/wifi", "ssid=Open"), "accepted") && net.psk.empty());
  // Fallback needs a changed access point password
  CHECK(code(g.call(true, "settings/fallback", "on=1"), "ap_default") && code(g.call(true, "settings/fallback", "on=x"), "args"));
  CHECK(code(g.call(true, "settings/ap", "|password=short"), "args") && net.changes.empty());
  r = g.call(true, "settings/ap", "|password=sekret-ap-pw");
  CHECK(code(r, "accepted") && has(r, "\"ap_default\":false") && net.changes.back() == console::Net::Change::AP_PASSWORD);
  CHECK(code(g.call(true, "settings/fallback", "on=1"), "accepted") && net.s.fallback());
  CHECK(code(g.call(true, "settings/ap", "|password=gate_admin"), "accepted") && !net.s.fallback());
  // The login: a typo changes nothing; a good one replaces it
  CHECK(!net.s.set_login("old", "old-pw"));
  CHECK(code(g.call(true, "settings/login", "user=a:b|password=x"), "args"));
  std::string u, p;
  CHECK(net.s.login(u, p) && u == "old");
  CHECK(code(g.call(true, "settings/login", "user=owner|password=sekret-login"), "accepted") && net.s.login(u, p) && u == "owner");
  CHECK(code(g.call(true, "settings/login", "clear=1"), "accepted") && !net.s.login(u, p));
  net.v.web_login = true;
  CHECK(code(g.call(true, "settings/login", "user=owner|password=x"), "web_login"));
  net.v.web_login = false;
  CHECK(code(g.call(true, "settings/language", "lang=de"), "args") && code(g.call(true, "settings/language", "lang=pl"), "accepted"));
  CHECK(has(g.call(false, "info"), "\"language\":\"pl\""));
  // Ordinary arguments in the form body too; a missing one is refused, an explicit empty one is the default
  CHECK(code(g.call(true, "settings/language", "|lang=en"), "accepted") && has(g.call(false, "info"), "\"language\":\"en\""));
  CHECK(code(g.call(true, "settings/language"), "args") && has(g.call(false, "info"), "\"language\":\"en\""));
  CHECK(code(g.call(true, "settings/language", "|lang="), "accepted") && has(g.call(false, "info"), "\"language\":\"\""));
  CHECK(code(g.call(true, "settings/language", "lang=pl|lang=en"), "accepted") && has(g.call(false, "info"), "\"language\":\"pl\""));
  // the host stores after the answer: a store that failed shows in info
  CHECK(has(g.call(false, "info"), "\"store_failed\":false"));
  net.v.store_failed = true;
  CHECK(has(g.call(false, "info"), "\"store_failed\":true"));
  net.v.store_failed = false;
  CHECK(code(g.call(true, "settings/reset", "confirm=yes"), "confirm") && !net.resets);
  CHECK(code(g.call(true, "settings/reset", "confirm=reset"), "resetting") && net.resets == 1);
  CHECK(code(g.call(false, "settings/reset"), "method") && code(g.call(true, "settings/nope"), "not_found"));
  // No password in any answer
  CHECK(!net.s.set_login("owner", "sekret-login"));
  for (const char *path : {"settings", "info"}) {
    r = g.call(false, path);
    CHECK(!has(r, "sekret") && !has(r, "gate_admin") && !has(r, "password"));
  }
  net.s.set_joined();
  CHECK(has(g.call(false, "info"), "\"ap_warn\":true") == false && has(g.call(false, "info"), "\"first_boot\":false"));
  // Joined with a LAN login but the default access point password: still to set up
  CHECK(has(g.call(false, "info"), "\"setup\":true"));
  net.v.button = true;
  CHECK(has(g.call(false, "info"), "\"ap_warn\":true"));
  // Network joined, own access point password, LAN login: set up, the page opens on Overview
  CHECK(!net.s.set_ap_password("own-ap-password") && has(g.call(false, "info"), "\"setup\":false"));
  net.s.clear_login();
  CHECK(has(g.call(false, "info"), "\"setup\":true"));
}

// Only an accepted write keeps service mode on: a refused one (secret in the query, bad or missing arguments, a
// conflict) does not, as a read does not
void settings_service_idle() {
  FakeNet net;
  console::Options o;
  o.net = &net;
  o.languages = {"en"};
  o.service_ms = 60000;
  Rig g(o);
  g.call(true, "service", "on=1&confirm=1");
  g.run(40000);
  CHECK(code(g.call(true, "settings/ap", "password=sekret-ap-pw"), "secret_in_query"));
  CHECK(code(g.call(true, "settings/language"), "args") && code(g.call(true, "settings/fallback", "on=1"), "ap_default"));
  CHECK(code(g.call(true, "settings/wifi", "ssid=|psk=12345678"), "args") && code(g.call(true, "settings/reset"), "confirm"));
  g.run(21000);
  CHECK(code(g.call(false, "service"), "off") && net.changes.empty());
  g.call(true, "service", "on=1&confirm=1");
  g.run(40000);
  CHECK(code(g.call(true, "settings/language", "lang=en"), "accepted"));
  g.run(21000);
  CHECK(code(g.call(false, "service"), "on"));
}

// No scan, no WHO answer: the one node heard sending state events (spec 3.4) takes the Stop, as the hub's does
void stop_before_scan() {
  Rig g;
  g.s.cu_present = false;
  g.run(10);
  CHECK(code(g.con->stop(), "no_control_unit") && has(g.call(false, "info"), "\"control_unit\":{\"found\":false"));
  g.s.cu_appears(g.t);  // reports its state once
  g.run(200);
  // the Stop only: the pages still see no control unit, and still scan
  const Response i = g.call(false, "info");
  CHECK(has(i, "\"control_unit\":{\"found\":false,\"addr\":null") && has(i, "},\"stop_to\":\"0003\","));
  CHECK(code(g.call(true, "cu/read"), "no_control_unit"));
  const size_t before = g.sent.size();
  CHECK(code(g.con->stop(), "queued"));
  g.run(100);
  const Bytes stop = link::make_frame(sim::CU, link::ME, link::DEP, proto::run_command(proto::SENDER_TOOL, 0x02));
  CHECK(std::count(g.sent.begin() + long(before), g.sent.end(), stop) == 1);
}

}  // namespace

int main() {
  query();
  service_classes();
  service_mode_ends();
  gate();
  raw_send();
  nodes_and_stop();
  stop_flood();
  stop_two_units();
  stop_alias_and_stamp();
  frames_cursor();
  intake_rules();
  settings_rules();
  button_rules();
  settings_api();
  stop_before_scan();
  codes_everywhere();
  receiver_pages();
  receiver_secret_frames();
  receiver_pin_interrupted();
  receiver_write_interrupted();
  receiver_readback_reconciles();
  receiver_service_off_list();
  receiver_learn_off();
  receiver_typed();
  receiver_cancel_after_pick();
  receiver_pin_unknown();
  receiver_two_clients();
  receiver_policy();
  receiver_erase();
  receiver_keys_short();
  remotes_paged();
  receiver_service_idle();
  settings_service_idle();
  cu_status_commands();
  cu_parameters();
  dev_menus();
  dev_state();
  receiver_second();
  cu_failed_reread();
  cu_status_after_job();
  cu_two_clients();
  cu_diag_dump();
  cu_goto();
  cu_policy();
  cu_odd_pages();
  psu_selftest();
  mc800_quirks();
  diag_decoding();
  cu_count_moves();
  teardown();
  std::cout << "test_console: " << checks << " checks passed\n";
}
