// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/console/console.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include "bust4/proto/decode.h"
#include "bust4/proto/dep.h"
#include "bust4/proto/dmp.h"
#include "bust4/proto/names.h"
#include "bust4/proto/safety.h"
#include "cu_state.h"
#include "json.h"

namespace bust4::console {

using link::View;
using transport::Result;
namespace J = json;

const char *const SERVICE_OFF = "service mode is off";
const char *const BUS_CLOSED = "the bus is closed to the console now";

static constexpr size_t MAX_HEARD = 32;
static constexpr uint32_t FRAMES_DEFAULT = 64, FRAMES_MAX = 64;
// A frames response stops adding frames at this many bytes (one frame more at most, under 1 KB): with the reply built
// in one reserved string, about 5 KB of heap per response on the bus task, whatever n asks for.
static constexpr size_t FRAMES_BYTES = 4096;

struct Console::Rec {
  uint32_t seq{0}, t{0};
  char dir{0};
  uint8_t len{0};
  uint8_t raw[link::MAX_FRAME]{};
};

struct Console::Heard {
  Addr a;
  int type{-1};  // the WHO answer (spec 4.5), -1 not known
  uint32_t count{0}, last{0};
  std::string product, hw, fw;  // 00/09, 0A, 0B as the last scan read them (spec 5.1, 6.1); "" not read
  uint32_t seen{0};  // renewed when type or identity changes, or a scan misses the node: its menu state is stale then
};

// ---------------- request

static int hexval(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static std::string url_decode(const std::string &s) {
  std::string o;
  for (size_t i = 0; i < s.size(); i++) {
    int hi, lo;
    if (s[i] == '+') o += ' ';
    else if (s[i] == '%' && i + 2 < s.size() && (hi = hexval(s[i + 1])) >= 0 && (lo = hexval(s[i + 2])) >= 0) {
      o += char(hi << 4 | lo);
      i += 2;
    } else {
      o += s[i];
    }
  }
  return o;
}

static void parse_pairs(const std::string &query, std::vector<std::pair<std::string, std::string>> &args) {
  args.clear();
  size_t i = 0;
  while (i <= query.size()) {
    size_t end = query.find('&', i);
    if (end == std::string::npos) end = query.size();
    const std::string kv = query.substr(i, end - i);
    if (!kv.empty()) {
      const size_t eq = kv.find('=');
      args.emplace_back(url_decode(kv.substr(0, eq)), eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1)));
    }
    i = end + 1;
  }
}

void Request::parse_query(const std::string &query) { parse_pairs(query, args); }

void Request::parse_form(const std::string &body) { parse_pairs(body, form); }

static const std::string *find(const std::vector<std::pair<std::string, std::string>> &v, const char *k) {
  for (const auto &a : v)
    if (a.first == k) return &a.second;
  return nullptr;
}

bool Request::in_query(const char *k) const { return find(args, k) != nullptr; }

bool Request::has(const char *k) const { return find(args, k) || find(form, k); }

std::string Request::arg(const char *k) const {
  const std::string *v = find(args, k);
  if (!v) v = find(form, k);
  return v ? *v : "";
}

// ---------------- service mode

bool Service::on(uint32_t now) const {
  if (on_ && now - last_ >= timeout_) on_ = false;  // final: only set() turns it on again
  return on_;
}

void Service::set(bool on, uint32_t now) {
  last_ = now;  // before on_: on_any_thread() never pairs a new on_ with an old last_
  on_ = on;
}

void Service::touch(uint32_t now) {
  if (on(now)) last_ = now;
}

void Service::passed(const uint8_t *f, size_t n, bool needs) {
  if (needs) armed_.assign(f, f + n);
  else armed_.clear();
}

void Service::sent(const uint8_t *f, size_t n, uint32_t now) {
  if (!armed_.empty() && armed_.size() == n && std::equal(armed_.begin(), armed_.end(), f)) touch(now);
  armed_.clear();
}

uint32_t Service::left_ms(uint32_t now) const { return on(now) ? timeout_ - (now - last_) : 0; }

const char *Service::needs(const uint8_t *f, size_t n) {
  if (proto::is_stop(f, n)) return nullptr;
  if (!link::frame_ok(f, n)) return "not a valid frame";
  const View v{f, n};
  if (proto::is_dmp(v)) {
    const uint8_t o = proto::op(v);
    // SET 0A/26 00 only ends learn mode (spec 6.4)
    if (o == proto::OP_SET && proto::dev(v) == 0x0A && proto::reg(v) == 0x26 && proto::off(v) == 0 &&
        proto::data_len(v) == 1 && proto::status(v) == 1 && proto::data(v)[0] == 0)
      return nullptr;
    if (!proto::is_request(v) || (o != proto::OP_GET && o != proto::OP_INFO)) return "not a register read";
    // A GET of a trigger, a delete or a secret is not a read (spec 5.2, 6.5, 9.1); its descriptor (INFO) is
    if (o == proto::OP_GET && (proto::reg_flags(proto::dev(v), proto::reg(v)) & (proto::NEVER_READ | proto::SECRET)))
      return "a read with side effects or a secret";
    return nullptr;
  }
  const uint8_t *m = v.msg();
  if (v.proto() == link::DEP && v.msg_len() == 4 && m[0] == proto::SENDER_TOOL && m[1] == 0x82 &&
      (m[2] <= 0x07 || (m[2] >= 0x0B && m[2] <= 0x1A)))
    return nullptr;
  return "not a read or an ordinary run command";
}

const char *Gate::check(const uint8_t *f, size_t n) const {
  const bool needs = raw_ || Service::needs(f, n);
  const char *why = !hub_.may_transmit()                    ? BUS_CLOSED
                    : needs && !svc_.on(hub_.bus().now()) ? SERVICE_OFF
                                                          : inner_.check(f, n);
  // A secret's GET needs service mode but is a read: like every read, it does not keep service mode on (raw: all do)
  const link::View v{f, n};
  const bool read = link::frame_ok(f, n) && proto::is_dmp(v) && proto::is_request(v) && proto::op(v) == proto::OP_GET;
  svc_.passed(f, n, !why && needs && (raw_ || !read));
  return why;
}

// ---------------- core

Core::~Core() {
  oxi_.reset();  // withdraws its requests
  cu_.reset();
  for (auto t : std::vector<transport::Ticket>(mine_)) hub_.bus().cancel(t);
}

transport::Ticket Core::submit(transport::Request r, transport::Callback cb, uint32_t now, bool raw) {
  if (raw && !raw_) {
    Result x;
    x.event = Result::FAILED;
    x.error = "raw send is not built in";
    cb(x);
    return 0;
  }
  return submit_(std::move(r), raw ? *raw_ : gate_, std::move(cb), now);
}

transport::Ticket Core::hold(Addr to, uint8_t action, transport::Callback cb, uint32_t now) {
  const Bytes f = link::make_frame(to, hub_.bus().me(), link::DEP, {proto::SENDER_TOOL, 0xC1, action, 0x64});
  return submit_(transport::Request::send(f), cu_gate_, std::move(cb), now);
}

transport::Ticket Core::submit_(transport::Request r, const transport::Policy &p, transport::Callback cb, uint32_t now) {
  auto ticket = std::make_shared<transport::Ticket>(0);
  *ticket = hub_.bus().submit(
      std::move(r), p,
      [this, ticket, cb = std::move(cb)](const Result &x) {
        if (x.event == Result::DONE || x.event == Result::FAILED)
          mine_.erase(std::remove(mine_.begin(), mine_.end(), *ticket), mine_.end());
        cb(x);
      },
      now);
  if (*ticket) mine_.push_back(*ticket);
  return *ticket;
}

roles::CuClient &Core::cu() {
  if (!cu_) cu_ = std::make_unique<roles::CuClient>(hub_.bus(), cu_gate_, gate_);
  return *cu_;
}

roles::OxiClient &Core::oxi() {
  if (!oxi_) {
    rx_gate_ = std::make_unique<Gate>(receiver_writes(), svc_, hub_);
    oxi_ = std::make_unique<roles::OxiClient>(hub_.bus(), rx_set_ ? rx_ : hub_.receiver(), *rx_gate_, gate_);
  }
  return *oxi_;
}

void Core::rx_to(Addr a) {
  if (oxi_ && !oxi_->receiver().same_node(a) && oxi_->idle()) oxi_.reset();
  rx_ = a;
  rx_set_ = true;
}

// ---------------- console

Console::Console(Hub &hub, Options o)
    : hub_(hub), o_(std::move(o)), svc_(o_.service_ms), cs_(std::make_unique<CuState>()), core_(hub_, svc_) {
  ring_.resize(std::max<size_t>(o_.ring, 1));
}

Console::~Console() = default;

Response Console::error(int status, const char *code, const std::string &text) {
  return {status, "application/json", "{\"ok\":false,\"code\":" + J::q(code) + ",\"error\":" + J::q(text) + "}"};
}

Response Console::busy() { return error(503, "busy", "too many console requests in progress, try again"); }

std::string Console::open_(const char *code) { return "{\"ok\":true,\"code\":" + J::q(code); }

void Console::close_(std::string &body, uint32_t now) const {
  body += ",\"service\":{\"on\":";
  body += J::b(svc_.on(now));
  body += ",\"left_s\":" + J::num(svc_.left_ms(now) / 1000) + ",\"timeout_s\":" + J::num(svc_.timeout_ms() / 1000) + "}}";
}

std::string Console::reply_(const char *code, const std::string &fields, uint32_t now) const {
  std::string body = open_(code);
  if (!fields.empty()) body += "," + fields;
  close_(body, now);
  return body;
}

bool Console::secret_(const Request &r, const char *k, std::string &v, const Reply &reply, uint32_t now) const {
  if (r.in_query(k)) {
    reply(fail_(400, "secret_in_query", std::string(k) + " goes in an application/x-www-form-urlencoded body, never in the URL", now));
    return false;
  }
  const std::string *f = find(r.form, k);
  v = f ? *f : "";
  return true;
}

Response Console::fail_(int status, const char *code, const std::string &text, uint32_t now,
                        const std::string &fields) const {
  Response r = error(status, code, text);
  r.body.pop_back();
  if (!fields.empty()) r.body += "," + fields;
  close_(r.body, now);
  return r;
}

// A Stop asked while a unit was known, with none left when it was to go out
const char *const NO_CONTROL_UNIT = "no control unit known";

// A transport or policy failure as a response: its code, its own text.
const char *err_code(const char *e, int &status, const char *other, int other_status) {
  using namespace transport;
  struct Map {
    const char *const *err;
    const char *code;
    int status;
  };
  static const Map M[] = {
      {&BUS_BUSY, "bus_busy", 409},   {&NO_REPLY, "no_reply", 504},       {&NO_ACK, "no_ack", 502},
      {&INTERRUPTED, "interrupted", 409}, {&DROPPED, "dropped", 409},   {&BUS_RESET, "bus_reset", 503},
      {&CANCELLED, "cancelled", 503}, {&BAD_PAGES, "bad_pages", 502},     {&SERVICE_OFF, "service_off", 403},
      {&BUS_CLOSED, "bus_closed", 409}, {&NO_CONTROL_UNIT, "no_control_unit", 409},
  };
  for (const auto &m : M)
    if (e == *m.err) {
      status = m.status;
      return m.code;
    }
  status = other_status;
  return other;  // by default the safety floor or a policy said no; the text says why
}

Response Console::bus_fail_(const char *err, uint32_t now) const {
  int status;
  const char *code = err_code(err, status);
  return fail_(status, code, err ? err : "failed", now);
}

void Console::handle(const Request &r, Reply reply, uint32_t now) {
  struct Route {
    bool post;
    const char *path;
    Handler fn;
  };
  static const Route R[] = {
      {false, "info", &Console::info_},     {false, "service", &Console::service_}, {true, "service", &Console::service_},
      {false, "frames", &Console::frames_}, {false, "nodes", &Console::nodes_},     {true, "nodes", &Console::scan_},
      {false, "remotes", &Console::remotes_},   {true, "remotes/read", &Console::list_},
      {true, "remotes/learn", &Console::learn_},  {true, "remotes/cancel", &Console::cancel_},
      {true, "remotes/remove", &Console::remove_}, {true, "remotes/enable", &Console::enable_},
      {true, "remotes/add", &Console::add_},       {true, "remotes/edit", &Console::edit_},
      {true, "remotes/erase", &Console::erase_},
      {false, "receiver", &Console::receiver_},   {true, "receiver/read", &Console::rx_read_},
      {true, "receiver/bit", &Console::bit_},
      {true, "receiver/pin", &Console::pin_},
      {false, "cu", &Console::cu_get_},         {true, "cu/read", &Console::cu_read_},
      {true, "cu/command", &Console::cu_command_}, {true, "cu/hold", &Console::cu_hold_},
      {true, "cu/goto", &Console::cu_goto_},
      {false, "cu/menu", &Console::menu_get_},  {true, "cu/menu", &Console::menu_read_},
      {true, "cu/section", &Console::section_}, {true, "cu/dump", &Console::dump_read_},
      {false, "cu/dump", &Console::dump_get_},  {true, "cu/cancel", &Console::cu_cancel_},
      {false, "cu/params", &Console::params_},  {true, "cu/param", &Console::param_set_},
      {false, "cu/diag", &Console::diag_get_},  {true, "cu/diag", &Console::diag_read_},
      {true, "cu/selftest", &Console::selftest_}, {false, "cu/psu", &Console::psu_get_},
      {true, "cu/psu", &Console::psu_read_},
      {false, "settings", &Console::settings_get_},  {true, "settings/wifi", &Console::settings_set_},
      {true, "settings/login", &Console::settings_set_}, {true, "settings/ap", &Console::settings_set_},
      {true, "settings/fallback", &Console::settings_set_}, {true, "settings/language", &Console::settings_set_},
      {true, "settings/reset", &Console::settings_set_},
  };
  if (is_stop(r)) return reply(stop());  // the host did not take it first
  // Motion asked before a Stop that came after it: the Stop wins, as over the bus queue (Bus: DROPPED)
  if (r.stamped && r.stops != stops_now() && r.post &&
      (r.path == "cu/command" || r.path == "cu/hold" || r.path == "cu/goto" || r.path == "raw"))
    return reply(bus_fail_(transport::DROPPED, now));
  if (r.post && r.path == "raw") {
    if (raw_handler_) return (this->*raw_handler_)(r, std::move(reply), now);
    return reply(fail_(404, "raw_off", "raw send is not built into this firmware (gate_console: raw_send)", now));
  }
  bool other_method = r.path == "stop";
  for (const auto &e : R) {
    if (r.path != e.path) continue;
    if (r.post == e.post) return (this->*e.fn)(r, std::move(reply), now);
    other_method = true;
  }
  if (other_method) return reply(fail_(405, "method", r.post ? "use GET" : "use POST", now));
  reply(fail_(404, "not_found", "no such endpoint", now));
}

bool Console::cu_addr_(Addr &a) const {
  if (hub_.control_unit_role()) return false;  // the bus speaks as the control unit itself
  if (hub_.control_unit(a)) return true;
  if (scan_found_cu_) {
    a = scan_cu_;
    return true;
  }
  // Several control units: the first one heard keeps the Stop (info lists how many there are)
  for (const auto &h : heard_)
    if (h.type == 0x04) {
      a = h.a;
      return true;
    }
  return false;
}

// Where the Stop goes: the control unit, else, as the hub does for its own Stop, the one node heard sending state or
// movement events (spec 3.4, 3.5) when none answered WHO (stand-by, spec 9.4). For the Stop only: the pages keep
// asking who is on the bus.
bool Console::stop_addr_(Addr &a) const {
  if (cu_addr_(a)) return true;
  if (hub_.control_unit_role() || ev_senders_ != 1) return false;
  a = ev_sender_;
  return true;
}

void Console::event_sender_(Addr from) {
  if (from.a == 0xFF || (from.e & 0x7F) == 0x7F) return;  // a broadcast or wildcard source is no node (spec 2.3)
  if (ev_senders_ == 0) {
    ev_sender_ = from;
    ev_senders_ = 1;
  } else if (!from.same_node(ev_sender_)) {
    ev_senders_ = 2;
  }
}

roles::CuClient &Console::cu_() {
  if (!core_.has_cu()) {
    // A stopped state, after our Stop went out: the gate stopped (spec 3.4, 7.1).
    core_.cu().on_state = [this](Addr from, const proto::StateEvent &e) {
      event_sender_(from);
      cu_seen_(from, &e, nullptr, core_.now());
      if (!proto::state_stopped(e.state)) return;
      for (const auto &u : units_)
        if (u.to.same_node(from)) confirmed_(u.to, u.sent);
    };
    core_.cu().on_movement = [this](Addr from, const proto::MovementEvent &m) {
      event_sender_(from);
      cu_seen_(from, nullptr, &m, core_.now());
    };
  }
  return core_.cu();
}

void Console::info_(const Request &r, Reply reply, uint32_t now) {
  const bool cu_role = hub_.control_unit_role();
  // Pages by what the hub has: the control-unit pages only where the bus speaks as a tool.
  // parameters: every node's settings, the receiver's among them
  static const char *const TOOL[] = {"status", "parameters", "diagnostics", "remotes", "bus", "settings"};
  static const char *const CU[] = {"remotes", "parameters", "bus", "settings"};
  std::string pages;
  for (const char *p : cu_role ? std::vector<const char *>(std::begin(CU), std::end(CU))
                               : std::vector<const char *>(std::begin(TOOL), std::end(TOOL)))
    pages += (pages.empty() ? "" : ",") + J::q(p);
  std::string langs;
  for (const auto &l : o_.languages) langs += (langs.empty() ? "" : ",") + J::q(l);
  Addr a;
  const bool cu = cu_addr_(a);
  Addr st;
  const bool stop_to = stop_addr_(st);  // where the Stop button's Stop goes
  const auto units = std::count_if(heard_.begin(), heard_.end(), [](const Heard &h) { return h.type == 0x04; });
  const auto c = core_.counters();
  int status;
  const std::string f = "\"name\":" + J::q(o_.name) + ",\"version\":" + J::q(VERSION) + ",\"build\":" + J::q(o_.build) + ",\"role\":" +
                        J::q(cu_role ? "control_unit" : "tool") + ",\"pages\":[" + pages + "],\"raw_send\":" +
                        J::b(raw_handler_ != nullptr) + ",\"languages\":[" + langs + "],\"simulator\":" +
                        J::b(o_.simulator) + ",\"via_ap\":" + J::b(r.on_ap) + ",\"scanned\":" + J::b(scan_asked_) +
                        ",\"control_unit\":{\"found\":" + J::b(cu) +
                        ",\"addr\":" + (cu ? J::addr(a) : "null") + ",\"count\":" + J::num(uint64_t(units)) +
                        "},\"stop_to\":" + (stop_to ? J::addr(st) : "null") + ",\"receiver\":" + J::addr(hub_.receiver()) +
                        ",\"bus\":{\"may_transmit\":" + J::b(hub_.may_transmit()) + ",\"head\":" + J::num(head_) +
                        ",\"rx\":" + J::num(c.rx) + ",\"tx\":" + J::num(c.tx) + ",\"bad\":" + J::num(c.bad) +
                        ",\"timeouts\":" + J::num(c.timeouts) + ",\"busy\":" + J::num(c.busy) + "},\"stop\":{\"asked\":" +
                        J::num(stop_asked_.load()) + ",\"sent\":" + J::num(stop_sent_) + ",\"stopped\":" +
                        J::num(stop_stopped_) + ",\"failed\":" + J::num(stop_failed_) + ",\"error\":" +
                        (stop_error_ ? J::q(err_code(stop_error_, status)) : "null") + "}," + net_info_();
  reply({200, "application/json", reply_("ok", f, now)});
}

void Console::service_(const Request &r, Reply reply, uint32_t now) {
  if (r.post) {
    const std::string on = r.arg("on");
    if (on == "1" && r.arg("confirm") != "1")
      return reply(fail_(400, "confirm", "turning service mode on needs confirm=1", now));
    if (on != "1" && on != "0") return reply(fail_(400, "args", "on=1&confirm=1 or on=0", now));
    svc_.set(on == "1", now);
    if (on == "0") cancel_job_(true);  // a learn session ends with service mode; a list read needs none
  }
  reply({200, "application/json", reply_(svc_.on(now) ? "on" : "off", "", now)});
}

void Console::tap(char dir, const uint8_t *f, size_t n, uint32_t now) {
  Rec &e = ring_[head_ % ring_.size()];
  e.seq = head_++;
  e.t = now;
  e.dir = dir;
  e.len = uint8_t(std::min(n, sizeof e.raw));
  memcpy(e.raw, f, e.len);
  if (dir == '>') svc_.sent(f, n, now);
  if (core_.has_cu()) core_.cu().tap(dir, f, n, now);
  if (core_.has_oxi()) core_.oxi().tap(dir, f, n, now);
  if (dir != '<' || !link::frame_ok(f, n)) return;
  const View v{f, n};
  const Addr from = v.from();
  if (from.a == 0xFF || (from.e & 0x7F) == 0x7F) return;  // broadcast or wildcard: not a node (spec 2.3)
  auto it = std::find_if(heard_.begin(), heard_.end(), [&](const Heard &h) { return h.a == from; });
  if (it == heard_.end()) {
    if (heard_.size() >= MAX_HEARD) heard_.erase(heard_.begin());
    heard_.push_back({from, -1, 0, 0, {}, {}, {}, ++seens_});
    it = heard_.end() - 1;
  }
  it->count++;
  it->last = now;
  // A WHO answer gives the node's type (spec 4.5)
  if (proto::is_dmp(v) && !proto::is_request(v) && proto::dev(v) == 0x00 && proto::reg(v) == 0x04 &&
      proto::status(v) == 0 && proto::data_len(v) >= 1 && it->type != proto::data(v)[0]) {
    it->type = proto::data(v)[0];
    it->seen = ++seens_;
  }
}

// A frame carrying the value of a register of that class (SECRET: a PIN, key or password, spec 5.1, 6.5; NEVER_SHOWN: a
// key or certificate, spec 6.5): its value bytes and the message checksum shown as --, the value in the decoded text as
// (hidden).
static bool secret_value(const uint8_t *f, size_t n, uint8_t flag) {
  if (!link::frame_ok(f, n)) return false;
  const View v{f, n};
  return proto::is_dmp(v) && proto::data_len(v) && (proto::reg_flags(proto::dev(v), proto::reg(v)) & flag);
}

// By position: the value and the message checksum as --, the text decoded with the value left out.
static void masked(const uint8_t *f, size_t n, std::string &hex, std::string &text) {
  const View v{f, n};
  const size_t from = size_t(proto::data(v) - f), to = from + proto::data_len(v);  // the value, then the checksum
  for (size_t i = 0; i < n; i++) {
    if (i) hex += ' ';
    hex += i >= from && i <= to ? "--" : link::hex(f + i, 1);
  }
  text = proto::decode_frame(f, n, nullptr, true);
}

// Bytes that are no valid frame (junk, a truncated or corrupted frame) may hold a secret's bytes: none shown.
static std::string redacted(size_t n) {
  std::string h;
  for (size_t i = 0; i < n; i++) h += i ? " --" : "--";
  return h;
}

void Console::frames_(const Request &r, Reply reply, uint32_t now) {
  const bool hide = !svc_.on(now);  // secrets show only in service mode
  uint32_t since = 0, n = FRAMES_DEFAULT;
  const uint32_t oldest = head_ > ring_.size() ? head_ - uint32_t(ring_.size()) : 0;
  if (!r.has("since")) since = head_ - std::min<uint32_t>(head_ - oldest, FRAMES_DEFAULT);
  if ((r.has("since") && !J::parse_uint(r.arg("since"), UINT32_MAX, since)) ||
      (r.has("n") && !J::parse_uint(r.arg("n"), UINT32_MAX, n)))
    return reply(fail_(400, "args", "since: a frame number; n: a count", now));
  n = std::min(n, FRAMES_MAX);
  const uint32_t lost = since < oldest ? oldest - since : 0;
  uint32_t s = std::max(since, oldest);
  if (s > head_) s = head_;  // a cursor from before a restart
  std::string b = open_("ok");
  b.reserve(FRAMES_BYTES + 1024);
  b += ",\"frames\":[";
  const size_t first = b.size();
  for (; s < head_ && n && b.size() - first < FRAMES_BYTES; s++, n--) {
    const Rec &e = ring_[s % ring_.size()];
    const char d[2] = {e.dir, 0};
    b += b.size() == first ? "{\"s\":" : ",{\"s\":";
    b += J::num(e.seq);
    b += ",\"t\":";
    b += J::num(e.t);
    b += ",\"d\":";
    b += J::q(d);
    b += ",\"h\":";
    // a secret only in service mode; a key or certificate as received, as anyone on the bus sees it, its value never
    // decoded (decode_frame, spec 6.5)
    if (hide && secret_value(e.raw, e.len, proto::SECRET) && !secret_value(e.raw, e.len, proto::NEVER_SHOWN)) {
      std::string h, x;
      masked(e.raw, e.len, h, x);
      b += J::q(h);
      b += ",\"x\":";
      b += J::q(x);
    } else if (hide && (e.dir == '!' || !link::frame_ok(e.raw, e.len))) {
      b += J::q(redacted(e.len));
      b += ",\"x\":\"\"";
    } else {
      b += J::q(link::hex(e.raw, e.len));
      b += ",\"x\":";
      b += J::q(e.dir == '!' ? std::string() : proto::decode_frame(e.raw, e.len));
    }
    b += '}';
  }
  b += "],\"next\":" + J::num(s) + ",\"head\":" + J::num(head_) + ",\"lost\":" + J::num(lost);
  close_(b, now);
  reply({200, "application/json", std::move(b)});
}

std::string Console::nodes_json_() const {
  Addr cu;
  const bool has_cu = cu_addr_(cu);
  const uint32_t now = core_.now();
  std::string out;
  for (const auto &h : heard_) {
    const char *kind = h.type == 0x04 || (has_cu && h.a == cu) ? "control_unit"
                       : h.type == 0x0A || h.a == hub_.receiver() ? "receiver"
                       : h.type >= 0                              ? "device"
                                                                  : "unknown";
    out += (out.empty() ? "{\"addr\":" : ",{\"addr\":") + J::addr(h.a) + ",\"type\":" +
           (h.type >= 0 ? J::num(uint32_t(h.type)) : "null") + ",\"kind\":" + J::q(kind) + ",\"heard\":" +
           J::num(h.count) + ",\"age_ms\":" + J::num(now - h.last) + ",\"product\":" + J::q(h.product) + ",\"hw\":" +
           J::q(h.hw) + ",\"fw\":" + J::q(h.fw) + "}";
  }
  return "\"scanned\":" + std::string(J::b(scanned_)) + ",\"nodes\":[" + out + "]";
}

uint32_t Console::seen_(Addr a) const {
  auto h = std::find_if(heard_.begin(), heard_.end(), [&](const Heard &x) { return x.a.same_node(a); });
  return h != heard_.end() ? h->seen : 0;
}

int Console::type_of_(Addr a) const {
  auto h = std::find_if(heard_.begin(), heard_.end(), [&](const Heard &x) { return x.a.same_node(a); });
  return h != heard_.end() && h->type >= 0 ? h->type : a.same_node(hub_.receiver()) ? 0x0A : -1;
}

void Console::nodes_(const Request &, Reply reply, uint32_t now) {
  reply({200, "application/json", reply_("ok", nodes_json_(), now)});
}

// Who answers WHO (spec 4.5), at the user's request: a read, free without service mode. auto=1: the page's own scan
// when it opens with no control unit known, once since start; after that only the user's button scans.
void Console::scan_(const Request &r, Reply reply, uint32_t now) {
  if (hub_.control_unit_role())
    return reply(fail_(409, "role", "the bus speaks as the control unit here: nodes are only listened to", now));
  Addr a;
  if (r.arg("auto") == "1" && (scan_asked_ || cu_addr_(a)))
    return reply(fail_(409, "scanned_before", "asked once since start: the scan button asks again", now));
  if (!hub_.may_transmit()) return reply(bus_fail_(BUS_CLOSED, now));
  scan_asked_ = true;
  auto out = std::make_shared<Reply>(std::move(reply));
  cu_().discover(
      [this, out](const roles::Discovery &d) {
        const uint32_t t = core_.now();
        if (d.error && d.nodes.empty()) return (*out)(bus_fail_(d.error, t));
        scanned_ = true;
        scan_found_cu_ = false;
        auto addrs = std::make_shared<std::vector<Addr>>();
        // A node the scan did not find may be gone, or another may answer there later
        for (auto &h : heard_)
          if (!d.error && std::none_of(d.nodes.begin(), d.nodes.end(), [&](const auto &n) { return n.addr == h.a; }))
            h.seen = ++seens_;
        for (const auto &n : d.nodes) {
          auto it = std::find_if(heard_.begin(), heard_.end(), [&](const Heard &h) { return h.a == n.addr; });
          if (it != heard_.end() && it->type != n.type) {
            it->type = n.type;
            it->seen = ++seens_;
          }
          addrs->push_back(n.addr);
          if (n.type == 0x04 && !scan_found_cu_) {
            scan_found_cu_ = true;
            scan_cu_ = n.addr;
          }
        }
        scan_about_(addrs, 0, d.nodes.size(), out);  // then each node's product, hardware and firmware
      },
      now);
}

// After a scan: node i's product, hardware and firmware, then the next node's; after the last, the scan's answer.
void Console::scan_about_(std::shared_ptr<std::vector<Addr>> addrs, size_t i, size_t found, std::shared_ptr<Reply> out) {
  if (i >= addrs->size())
    return (*out)({200, "application/json", reply_("scanned", "\"found\":" + J::num(found) + "," + nodes_json_(), core_.now())});
  const Addr a = (*addrs)[i];
  cu_().about(
      a,
      [this, addrs, i, found, out, a](const roles::Identity &id) {
        auto it = std::find_if(heard_.begin(), heard_.end(), [&](const Heard &h) { return h.a == a; });
        if (it != heard_.end()) {
          // Another product, hardware or firmware where one was read: another unit, or it was updated
          auto differs = [](const std::string &was, const std::string &got) { return !was.empty() && was != got; };
          if (!id.error && (differs(it->product, id.product) || differs(it->hw, id.hw) || differs(it->fw, id.fw)))
            it->seen = ++seens_;
          it->product = id.product;
          it->hw = id.hw;
          it->fw = id.fw;
        }
        scan_about_(addrs, i + 1, found, out);
      },
      core_.now());
}

Response Console::stop() {
  if (!cu_known_) return error(409, "no_control_unit", "no control unit known: scan the bus first");
  const uint32_t n = ++stop_asked_;
  return {200, "application/json", "{\"ok\":true,\"code\":\"queued\",\"stop\":" + J::num(n) + "}"};
}

void Console::step(uint32_t now) {
  svc_.on(now);  // its end is final even when no request comes
  if (core_.has_oxi()) core_.oxi().tick(now);
  if (core_.has_cu()) core_.cu().tick(now);  // ends a go_to's moved window (spec 5.2)
  if (!hub_.control_unit_role()) cu_();
  Addr a;
  cu_known_ = stop_addr_(a);
  const uint32_t asked = stop_asked_;
  if (asked == stop_taken_) return;
  stop_taken_ = asked;
  if (!cu_known_) {
    stop_failed_ = asked;
    stop_error_ = NO_CONTROL_UNIT;
    return;
  }
  // Stops asked meanwhile are one per unit: one still waiting to go out to this unit covers them (step() runs before
  // the bus hands out its next frame, so they were asked before it left). A Stop for another unit goes out too.
  for (auto &w : waiting_)
    if (w->to.same_node(a)) {
      w->n = asked;
      return;
    }
  stop_(a, asked, now);
}

Console::Unit &Console::unit_(Addr to) {
  auto u = std::find_if(units_.begin(), units_.end(), [&](const Unit &x) { return x.to.same_node(to); });
  if (u != units_.end()) return *u;
  if (units_.size() >= MAX_HEARD) units_.erase(units_.begin());
  units_.push_back({to, 0, 0, 0, 0});
  return units_.back();
}

// The exact Stop (spec 3.2) from our own client, then 04/01 to see the gate stopped (spec 3.1, 8.1).
void Console::stop_(Addr to, uint32_t n, uint32_t now) {
  auto w = std::make_shared<StopTo>(StopTo{to, n});
  waiting_.push_back(w);
  roles::CuClient &cu = cu_();
  std::lock_guard<std::mutex> l(stop_mu_);  // stops_now sees both counts or neither; the callbacks take no lock
  // Only a Stop the bus counted is ours to take off its count: one it refused stays counted in stop_asked_, so the
  // stamp never goes backwards and motion admitted before it stays refused.
  const uint32_t before = core_.stops();
  cu.stop(
      to,
      [this, w](const Result &r) {
        const auto it = std::find(waiting_.begin(), waiting_.end(), w);
        if (it != waiting_.end() && (r.event == Result::SENT || r.event == Result::FAILED)) waiting_.erase(it);
        if (r.event == Result::SENT) {
          stop_sent_ = std::max(stop_sent_, w->n);
          Unit &u = unit_(w->to);
          if (u.stopped >= u.sent) u.open = w->n;
          u.sent = std::max(u.sent, w->n);
          if (u.failed && u.failed <= w->n) u.failed = 0;  // a later Stop to it went out: that one is confirmed instead
        }
        if (r.event == Result::FAILED) {
          stop_failed_ = std::max(stop_failed_, w->n);
          stop_error_ = r.error;
          Unit &u = unit_(w->to);  // a Stop of another unit confirmed later does not confirm this one
          if (u.failed == 0) u.failed = w->n;
          confirmed_(w->to, 0);
        }
        if (r.event == Result::DONE) owe_(w->to, w->n);
      },
      now);
  own_stops_ += core_.stops() - before;
}

// A status read owed to the unit a Stop went to; one at a time, at most one more per unit.
void Console::owe_(Addr to, uint32_t n) {
  auto o = std::find_if(owed_.begin(), owed_.end(), [&](const StopTo &x) { return x.to.same_node(to); });
  if (o == owed_.end()) owed_.push_back({to, n});
  else o->n = std::max(o->n, n);
  if (!status_wait_) status_next_();
}

void Console::status_next_() {
  if (owed_.empty()) return;
  const StopTo o = owed_.front();
  owed_.erase(owed_.begin());
  status_wait_ = true;
  cu_().status(o.to, [this, o](const roles::Status &s) {
    status_wait_ = false;
    if (!s.error && proto::state_stopped(s.state)) confirmed_(o.to, o.n);
    status_next_();
  }, core_.now());
}

void Console::status_seen_(Addr unit, const roles::Status &s) {
  if (s.error || !proto::state_stopped(s.state)) return;
  for (const auto &u : units_)
    if (u.to.same_node(unit)) confirmed_(u.to, u.sent);
}

// The unit confirmed every Stop up to n that went to it; stopped is the latest Stop number below every unit's open one.
void Console::confirmed_(Addr unit, uint32_t n) {
  for (auto &u : units_)
    if (u.to.same_node(unit)) u.stopped = std::max(u.stopped, n);
  uint32_t open = UINT32_MAX;  // the first Stop not confirmed by its unit
  for (const auto &u : units_) {
    if (u.stopped < u.sent) open = std::min(open, u.open);
    if (u.failed) open = std::min(open, u.failed);
  }
  for (const auto &u : units_)
    if (u.stopped < open) stop_stopped_ = std::max(stop_stopped_, u.stopped);
}

}  // namespace bust4::console
