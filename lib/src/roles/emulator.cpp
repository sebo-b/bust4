// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/roles/emulator.h"
#include <algorithm>
#include <cstring>
#include "bust4/proto/dmp.h"

namespace bust4::roles {

using link::Bytes;
using link::View;
using namespace proto;
using transport::Request;
using transport::Result;

namespace {
constexpr uint32_t REFRESH_MS = 60000;
constexpr uint32_t ECHO_MS = 2000;  // how long a sent frame is expected back as echo; a split-wire port never echoes
constexpr link::Addr CU_ADDR{0x00, 0x03};
// From a tool address (spec 2.3): a control unit drops frames from its own address (spec 2.4), not this one.
Bytes probe_frame() { return link::make_frame(link::BROADCAST, link::ME, link::DMP, dmp_get(0x04, 0x00)); }
}  // namespace

const char *Emulator::Frames::check(const uint8_t *f, size_t n) const {
  if (!link::frame_ok(f, n)) return "not a valid frame";
  View v{f, n};
  const uint8_t *m = v.msg();
  if (v.proto() == link::DMP && v.msg_len() == 6 && m[0] == 0x04 && m[1] == 0x00 && m[2] == 0x19 && m[3] == 0x01 &&
      m[4] == 0x00 && m[5] == type_)
    return nullptr;
  if (v.proto() == link::DEP && v.to() == link::BROADCAST && v.msg_len() == 6 && m[0] == 0x04 && m[1] == 0x02 && !m[3] &&
      !m[4] && !m[5])
    return nullptr;
  static const uint8_t PROBE[] = {0x04, 0x00, 0x99, 0x00, 0x00};
  if (v.proto() == link::DMP && v.to() == link::BROADCAST && v.from() == link::ME && v.msg_len() == sizeof PROBE &&
      !memcmp(m, PROBE, sizeof PROBE))
    return nullptr;
  return "not a frame the emulator sends";
}

Emulator::Emulator(transport::Bus &bus, uint8_t type, uint32_t listen_ms, bool echo)
    : bus_(bus), policy_(type), type_(type), listen_ms_(listen_ms), echo_(echo) {}

Emulator::~Emulator() {
  *alive_ = false;
  for (transport::Ticket t : pending_) bus_.cancel(t);
}

bool Emulator::start(uint32_t now) {
  if (mode_ != Mode::IDLE || !bus_.me().same_node(CU_ADDR)) return false;
  mode_ = Mode::LISTENING;
  start_ = now;
  send_(probe_frame(), now, true);
  return true;
}

void Emulator::send_(const Bytes &f, uint32_t now, bool probe) {
  const transport::Ticket t = bus_.submit(Request::send(f), policy_, [this, probe, alive = alive_](const Result &r) {
    if (!*alive) return;
    if (probe && r.event == Result::SENT) {
      probed_ = true;
      probe_at_ = bus_.now();
    }
    if (r.event != Result::DONE && r.event != Result::FAILED) return;
    pending_.erase(std::remove(pending_.begin(), pending_.end(), r.ticket), pending_.end());
    if (probe && !probed_ && mode_ == Mode::LISTENING) probe_due_ = true;  // never left (a busy line): again on tick
  }, now);
  if (t) pending_.push_back(t);
}

// 04 02 <state> 00 00 00 to FF FF, the 6-byte form (spec 3.4).
void Emulator::send_state_(uint32_t now) {
  if (mode_ != Mode::RUNNING || !has_state_) return;
  last_state_ = now;
  send_(link::make_frame(link::BROADCAST, bus_.me(), link::DEP, {0x04, 0x02, state_, 0x00, 0x00, 0x00}), now);
}

void Emulator::set_state(uint8_t state, uint32_t now) {
  if (has_state_ && state == state_) return;
  has_state_ = true;
  state_ = state;
  send_state_(now);
}

void Emulator::refuse_() {
  mode_ = Mode::REFUSED;
  mine_.clear();
  while (!pending_.empty()) {
    const transport::Ticket t = pending_.front();
    pending_.pop_front();
    bus_.cancel(t);
  }
  if (on_refused) on_refused();
}

void Emulator::tap(char dir, const uint8_t *f, size_t n, uint32_t now) {
  if (mode_ == Mode::IDLE || mode_ == Mode::REFUSED) return;
  while (!mine_.empty() && now - mine_.front().at > ECHO_MS) mine_.pop_front();
  View v{f, n};
  if (dir == '>') {  // ours, on the wire: its echo is expected (the probe's comes back as '<' and is never matched)
    if (echo_) mine_.push_back({Bytes(f, f + n), now});
    return;
  }
  if (dir == '=') {  // FROM is our address
    auto it = std::find_if(mine_.begin(), mine_.end(), [&](const Mine &m) { return m.f.size() == n && std::equal(f, f + n, m.f.begin()); });
    if (it == mine_.end()) return refuse_();  // someone else is the control unit
    mine_.erase(it);
    return;
  }
  // An answer to the probe, or a type reply (04/00, status 00 and a type) to anyone else such as the receiver's
  // search, from whatever address: a control unit (spec 4.5, 6.10; 00 03 is only its default, spec 2.3). Not from the
  // receiver: some receivers answer this broadcast too (spec 4.5); its broadcast after binding has no type (spec 6.10).
  if (dir == '<' && is_dmp(v) && !is_request(v) && dev(v) == 0x04 && reg(v) == 0x00 &&
      (v.to().same_node(link::ME) || (status(v) == 0 && data_len(v) >= 1)) &&
      !(has_receiver_ && v.from().same_node(receiver_)))
    return refuse_();
  // A state or movement event (sender 04, spec 3.4, 3.5) from another address: a control unit that missed the probe.
  if (dir == '<' && v.proto() == link::DEP && v.msg_len() >= 2 && v.msg()[0] == 0x04 &&
      (v.msg()[1] == 0x02 || v.msg()[1] == 0x40))
    return refuse_();
  // The receiver's search: GET 04/00 to FF FF (spec 6.10). Answer the asker with our type, then the state.
  if (dir != '<' || mode_ != Mode::RUNNING || !is_dmp(v) || !is_request(v) || op(v) != OP_GET || dev(v) != 0x04 ||
      reg(v) != 0x00 || !(v.to() == link::BROADCAST))
    return;
  send_(link::make_frame(v.from(), bus_.me(), link::DMP, {0x04, 0x00, 0x19, 0x01, 0x00, type_}), now);
  send_state_(now);
}

void Emulator::tick(uint32_t now) {
  if (mode_ == Mode::LISTENING) {
    if (probe_due_) {
      probe_due_ = false;
      send_(probe_frame(), now, true);
    }
    if (probed_ && now - start_ >= listen_ms_ && now - probe_at_ >= transport::REPLY_MS) {
      mode_ = Mode::RUNNING;
      send_state_(now);  // a state set while listening
    }
  } else if (mode_ == Mode::RUNNING && has_state_ && now - last_state_ >= REFRESH_MS) {
    send_state_(now);
  }
}

uint32_t Emulator::next_deadline(uint32_t now) const {
  auto in = [now](uint32_t t) { return now + uint32_t(std::max<int32_t>(0, int32_t(t - now))); };
  if (mode_ == Mode::LISTENING && probe_due_) return now;
  if (mode_ == Mode::LISTENING && probed_) return std::max(in(start_ + listen_ms_), in(probe_at_ + transport::REPLY_MS));
  if (mode_ == Mode::LISTENING) return now + transport::MAX_WAIT_MS;  // the probe waits for the line
  if (mode_ == Mode::RUNNING && has_state_) return in(last_state_ + REFRESH_MS);
  return now + transport::MAX_WAIT_MS;
}

}  // namespace bust4::roles
