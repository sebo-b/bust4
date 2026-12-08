// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "sim.h"
#include <algorithm>
#include <cstring>
#include "bust4/proto/desc.h"
#include "bust4/proto/dep.h"
#include "bust4/proto/records.h"

namespace bust4::sim {

using link::View;
using namespace proto;

static constexpr size_t PAGE = 28;  // data bytes per reply page
static constexpr uint32_t MOVE_MS = 6000, MOVE_EVENT_MS = 500, SEARCH_MS = 4000, RX_SEARCH_MS = 10500;
static constexpr Addr EVENTS{0xFF, 0x01};  // where state events go (spec 2.3)
static constexpr uint8_t CAUSE_RADIO = 1, CAUSE_BUS = 25;  // spec 7.2

static bool after(uint32_t now, uint32_t t) { return int32_t(now - t) >= 0; }
static uint32_t key(int node, uint8_t d, uint8_t r, int i) {
  return uint32_t(node) << 24 | uint32_t(d) << 16 | uint32_t(r) << 8 | uint32_t(i);
}
static const Reg *find(const Fixture &fx, uint8_t d, uint8_t r) {
  for (const auto &e : fx.regs)
    if (e.dev == d && e.reg == r) return &e;
  return nullptr;
}
// Addressed reception, spec 2.2.
static bool accepts(Addr to, Addr self) {
  return (to.a == self.a || to.a == 0xFF) && ((to.e & 0x7F) == (self.e & 0x7F) || (to.e & 0x7F) == 0x7F);
}

Sim::Sim(const Fixture &cu, const Fixture &rx) : cu_(cu), rx_fx_(rx), slots_(SLOTS * REC, 0xFF) {
  const Fixture *fxs[] = {&cu, &rx, &power_supply(), &receiver2()};
  for (int node = 0; node < 4; node++)
    for (const auto &e : fxs[node]->regs) {
      vals_[key(node, e.dev, e.reg, 0)] = e.val0;
      if (e.indexed) vals_[key(node, e.dev, e.reg, 1)] = e.val1;
    }
  const Reg *open = find(cu, 4, 0x12);
  open_pos_ = open ? int(be_value(open->val0.data(), open->val0.size())) : 100;
  // one stored Mode I remote in slot 0, synthetic serial 000101 (spec 6.3 record layout)
  const uint8_t r0[REC] = {0x01, 0x01, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00};
  memcpy(slots_.data(), r0, REC);
}

Bytes Sim::value(uint8_t d, uint8_t r, int i) const {
  auto it = vals_.find(key(d == 0x0A, d, r, i));
  return it == vals_.end() ? Bytes{} : it->second;
}

Bytes Sim::value_at(Addr n, uint8_t d, uint8_t r, int i) const {
  auto it = vals_.find(key(n == PSU ? 2 : 3, d, r, i));
  return it == vals_.end() ? Bytes{} : it->second;
}

int Sim::node_(const Fixture &fx) const {
  return &fx == &cu_ ? 0 : &fx == &rx_fx_ ? 1 : &fx == &power_supply() ? 2 : 3;
}

size_t Sim::slots_used() const {
  size_t n = 0;
  for (size_t i = 0; i < SLOTS; i++) n += !slot_empty(slot(i), REC);
  return n;
}

uint32_t Sim::delay_() {
  rnd_ = rnd_ * 1103515245 + 12345;
  return reply_min + (rnd_ >> 16) % (reply_max - reply_min + 1);
}

void Sim::queue_(const Bytes &f, uint32_t now) {
  uint32_t due = now + delay_();
  if (!out_.empty() && after(out_.back().due, due)) due = out_.back().due + 2;  // keep the order
  frames_out++;
  // A truncated copy right before the good frame: the deframer must rescan and still find it.
  if (inject_truncated && ++replies_ % 40 == 0) {
    truncated++;
    Bytes bad(f.begin(), f.begin() + 5);
    bad.insert(bad.end(), f.begin(), f.end());
    out_.push_back({due, bad});
  } else {
    out_.push_back({due, f});
  }
}

void Sim::reply_(Addr self, const View &q, uint8_t run, uint8_t end, uint8_t status, const Bytes &data, uint32_t now) {
  Bytes m{dev(q), reg(q), run, end, status};
  m.insert(m.end(), data.begin(), data.end());
  queue_(link::make_frame(q.from(), self, link::DMP, m), now);
}

void Sim::event_(uint32_t now, Addr to, const Bytes &msg) {
  const Bytes f = link::make_frame(to, CU, link::DEP, msg);
  queue_(f, now);
  // The receiver on the same bus hears it too, whatever its TO (spec 3.4, 9.6): it restarts the search period (6.10)
  StateEvent e;
  if (parse_state_event(View{f.data(), f.size()}, e)) {
    rx_heard_state = e.state;
    rx_search_next_ = now + RX_SEARCH_MS;
  }
}

void Sim::feed(const uint8_t *b, size_t n, uint32_t now) {
  rx_.feed(
      b, n, now, [&](const uint8_t *f, size_t len) { on_frame_(View{f, len}, now); },
      [](const char *, const uint8_t *, size_t) {});
}

void Sim::cu_appears(uint32_t now) {
  if (!cu_present && moving_) {
    moving_ = false;
    state_ = 1;
  }
  cu_present = true;
  event_(now, EVENTS, {0x04, 0x02, state_, 0, 0, 0, 0, 0});
}

void Sim::on_frame_(const View &v, uint32_t now) {
  if (v.from().same_node(CU) && !heard_cu) {
    heard_cu = true;
    heard_cu_at = now;
  }
  const bool to_cu = cu_present && accepts(v.to(), CU) && !(v.from() == CU), to_rx = accepts(v.to(), RX) && !(v.from() == RX);
  StateEvent e;
  // spec 6.10: any state event restarts the search period, whatever its TO (spec 3.4, 9.6)
  if (!(v.from() == RX) && parse_state_event(v, e)) {
    rx_heard_state = e.state;
    rx_search_next_ = now + RX_SEARCH_MS;
  }
  if (is_dmp(v) && is_request(v)) {
    const bool who = dev(v) == 0 && reg(v) == 4 && op(v) == OP_GET;
    if (crowded && who) {
      if (to_rx) rx_dmp_(v, now);
      reply_({0x00, 0x7F}, v, 0x19, 1, 0, {0x04}, now);
      if (to_cu) cu_dmp_(v, now);
      if (to_cu) reply_({0x00, 0x05}, v, 0x19, 1, 0, {0x04}, now);
      return;
    }
    if (to_cu) cu_dmp_(v, now);
    if (to_rx) rx_dmp_(v, now);
    if (psu_present && accepts(v.to(), PSU) && !(v.from() == PSU)) extra_dmp_(power_supply(), PSU, v, now);
    if (rx2_present && accepts(v.to(), RX2) && !(v.from() == RX2)) extra_dmp_(receiver2(), RX2, v, now);
  } else if (is_dmp(v) && to_rx && rx_search && !rx_bound_ && dev(v) == 4 && reg(v) == 0 && !status(v) && data_len(v)) {
    bind_(now);  // someone answered the search with a type
  } else if (v.proto() == link::DEP && to_cu) {
    cu_dep_(v, now);
  }
}

// Bound: one broadcast whose meaning is UNKNOWN, then no more searching (spec 6.10).
void Sim::bind_(uint32_t now) {
  rx_bound_ = true;
  queue_(link::make_frame(link::BROADCAST, RX, link::DMP, {0x04, 0x00, 0x19, 0x01, 0x01}), now);
}

// One page of v from the requested offset; past the end, an empty final page.
void Sim::page_(Addr self, const View &q, const Bytes &v, uint32_t now) {
  const size_t at = std::min<size_t>(proto::off(q), v.size()), c = std::min(PAGE, v.size() - at);
  const bool plus = end_plus_one && dev(q) == 4 && reg(q) == end_plus_one;
  reply_(self, q, at + c >= v.size() ? 0x19 : 0x18, uint8_t(proto::off(q) + c + plus), 0,
         Bytes(v.begin() + at, v.begin() + at + c), now);
}

// GET, SET and INFO on a register of the fixture, with paging, indexes and status codes (spec 4.2-4.4).
bool Sim::plain_(const Fixture &fx, Addr self, const View &q, uint32_t now) {
  const uint8_t d = dev(q), r = reg(q), o = op(q);
  const uint8_t *in = data(q);
  const size_t n = data_len(q);
  const int node = node_(fx);
  const uint8_t set_run = node == 1 || node == 3 ? 0x39 : 0x29;  // SET done; receivers answer 39 (spec 4.2)
  if (!(o & F_ACK)) {
    reply_(self, q, o & 0x7F, 0, 0xFC, {}, now);
    return false;
  }
  const Reg *e = find(fx, d, r);
  if (!e) {
    reply_(self, q, o & 0x7F, 0, 0xFD, {}, now);
    return false;
  }
  if (o == OP_INFO) {
    // No descriptor: F0, except a register that is only listed (spec 6.2), which answers 00 and nothing else.
    if (e->info.empty()) reply_(self, q, 0x09, 0, !e->can_get && !e->can_set ? 0x00 : 0xF0, {}, now);
    else reply_(self, q, 0x09, uint8_t(e->info.size()), 0, e->info, now);
    return false;
  }
  if (o == OP_GET) {
    if (!e->can_get) {
      reply_(self, q, 0x19, 0, e->can_set ? 0xF1 : 0xFD, {}, now);
      return false;
    }
    if (e->indexed && n == 3) {
      if (in[0] >= 2) {
        reply_(self, q, 0x19, 0, 0xF1, {}, now);
        return false;
      }
      Bytes v{in[0]};
      Bytes cur = vals_[key(node, d, r, in[0])];
      v.insert(v.end(), cur.begin(), cur.end());
      reply_(self, q, 0x19, uint8_t(v.size()), 0, v, now);
      return true;
    }
    page_(self, q, vals_[key(node, d, r, 0)], now);
    return true;
  }
  if (o == OP_SET) {
    if (!e->can_set) {
      reply_(self, q, set_run, 0, e->can_get ? 0xF2 : 0xFD, {}, now);
      return false;
    }
    if (e->indexed) {
      if (n < 1 || in[0] >= 2) {
        reply_(self, q, set_run, 0, 0xF2, {}, now);
        return false;
      }
      vals_[key(node, d, r, in[0])] = Bytes(in + 1, in + n);  // no range check, as on real units (spec 4.4)
    } else {
      vals_[key(node, d, r, 0)] = Bytes(in, in + n);
    }
    reply_(self, q, set_run, 0, 0, {}, now);
    return true;
  }
  reply_(self, q, o & 0x7F, 0, 0xFC, {}, now);
  return false;
}

void Sim::cu_dmp_(const View &q, uint32_t now) {
  const uint8_t d = dev(q), r = reg(q), o = op(q);
  const uint8_t *in = data(q);
  const size_t n = data_len(q);
  if (d == 0 && r == 0xF0 && (o & F_SET)) {  // spec 10: would reboot into the bootloader
    bootloader_hits++;
    return;
  }
  if (d == 0x0A) return;  // the receiver's device
  if (d != 0 && d != 4) {
    reply_(CU, q, o & 0x7F, 0, 0xFE, {}, now);
    return;
  }
  if (d == 0 && r == 0x10 && o == OP_GET) {  // menu, paged, data = profile 04 (spec 4.6)
    if (n < 1 || in[0] != 4) {
      reply_(CU, q, 0x19, 0, 0xF1, {}, now);
      return;
    }
    page_(CU, q, cu_.menu, now);
    return;
  }
  if (d == 4 && r == 1 && o == OP_GET) {  // spec 8.1
    reply_(CU, q, 0x19, 4, 0, {state_, 0xFF, last_, 0}, now);
    if (vanish_after_status) cu_present = vanish_after_status = false;
    return;
  }
  if (d == 4 && r == 8 && o == OP_INFO && refuse_commands > 0) {
    refuse_commands--;
    reply_(CU, q, 0x09, 0, 0xFD, {}, now);
    return;
  }
  if (relist && d == 4 && r == 0x61 && o == OP_INFO) {  // command modes by value (spec 4.5), one item fewer
    const Bytes info{0x01, 0x00, 0xF3, 0x61, 0x03, 0x01, 0x02, 0x03};
    reply_(CU, q, 0x09, uint8_t(info.size()), 0, info, now);
    return;
  }
  if (mc800_selftest && d == 4 && r == 0xDE && (o == OP_INFO || o == OP_GET)) {
    if (o == OP_INFO) reply_(CU, q, 0x09, 0, 0xF2, {}, now);
    else reply_(CU, q, 0x19, 2, 0, {0, 0}, now);
    return;
  }
  const Reg *e = find(cu_, d, r);
  if (o == OP_SET) cu_sets++;
  if (d == 4 && r == 0x0F) {  // go to position (spec 5.2): no descriptor, 6 data bytes
    if (o == OP_INFO) {  // a register with no descriptor (F0), or absent on a unit without it (FD, spec 4.3)
      reply_(CU, q, 0x09, 0, cu_.has_goto ? 0xF0 : 0xFD, {}, now);
      return;
    }
    if (o == OP_GET) {
      if (!cu_.has_goto) {
        reply_(CU, q, 0x19, 0, 0xFD, {}, now);
        return;
      }
      const int leaf = open_pos_ > 0 ? std::min(1000, pos_ * 1000 / open_pos_) : 0;
      // 6 bytes, as the SET's layout (bytes 0-1 unused), with FFFF in bytes 4-5 on a single-leaf unit
      Bytes v{0x00, 0x00, uint8_t(leaf >> 8), uint8_t(leaf)};
      if (cu_.two_leaves) v.insert(v.end(), {uint8_t(leaf >> 8), uint8_t(leaf)});
      else v.insert(v.end(), {0xFF, 0xFF});
      reply_(CU, q, 0x19, uint8_t(v.size()), 0, v, now);
      return;
    }
    if (o == OP_SET) {
      if (!cu_.has_goto) {
        reply_(CU, q, 0x29, 0, 0xFD, {}, now);
        return;
      }
      if (n != 6) {
        reply_(CU, q, 0x29, 0, 0xF2, {}, now);
        return;
      }
      const int leaf1 = in[2] << 8 | in[3], leaf2 = in[4] << 8 | in[5];
      // A target above 1000, or no learned positions: 00 and nothing moves (spec 5.2)
      if (in[0] || in[1] || leaf1 > 1000 || (leaf2 != 0xFFFF && leaf2 > 1000) || goto_unlearned) {
        reply_(CU, q, 0x29, 0, 0, {}, now);
        return;
      }
      // One motor is modelled: leaf 1 drives it, leaf 2 is accepted as a target and not moved separately
      start_move_to_(open_pos_ > 0 ? leaf1 * open_pos_ / 1000 : 0, now);
      reply_(CU, q, 0x29, 0, goto_refused ? 0xF2 : 0, {}, now);
      return;
    }
    reply_(CU, q, o & 0x7F, 0, 0xFC, {}, now);
    return;
  }
  if (o == OP_SET && d == 4 && r == 0x85 && n >= 1) {  // refused (F2) and taken all the same (spec 4.3)
    vals_[key(0, 4, 0x85, 0)] = Bytes(in, in + n);
    reply_(CU, q, 0x29, 0, 0xF2, {}, now);
    return;
  }
  if (o == OP_SET && e && e->can_set && d == 4 && r == 0xDE) {  // self-test (spec 5.2): no data, held back while moving
    selftest_starts++;
    if (!n) selftest_wait_ = true;
    reply_(CU, q, 0x29, 0, n ? 0xF2 : 0, {}, now);
    return;
  }
  if (o == OP_SET && e && e->can_set && n >= 1) {  // triggers (spec 5.2, 9.1)
    if (d == 4 && r == 0x0C) delete_hits++;
    if (d == 4 && r == 0x0B && in[0]) {
      state_ = 9;
      search_end_ = now + SEARCH_MS;
      search_done_ = 11;
    }
    if (d == 4 && r == 0x0A && in[0]) {
      state_ = 8;
      search_end_ = now + SEARCH_MS / 2;
      search_done_ = 10;
    }
    if (d == 4 && r == 0xB4) vals_[key(0, 4, 0xB2, 0)] = {0, 0, 0, 0};
  }
  plain_(cu_, CU, q, now);
}

// A node with plain register access only: its own device and device 00, FE for another device (spec 4.3). Its menu is
// 00/10 with its profile as data (a power supply, spec 4.6), or, a receiver's, the information menu 00/0F (spec 6.1),
// with 00/10 refused.
void Sim::extra_dmp_(const Fixture &fx, Addr self, const View &q, uint32_t now) {
  const uint8_t d = dev(q), r = reg(q), o = op(q);
  const Reg *who = find(fx, 0, 0x04);
  const uint8_t type = who ? who->val0[0] : 0;
  if (d == 0 && r == 0xF0 && (o & F_SET)) {
    bootloader_hits++;
    return;
  }
  if (d != 0 && d != type) {
    reply_(self, q, o & 0x7F, 0, 0xFE, {}, now);
    return;
  }
  if (type == 0x0A && d == 0 && r == 0x0F && o == OP_GET) {
    reply_(self, q, 0x19, uint8_t(fx.menu.size()), 0, fx.menu, now);
    return;
  }
  if (type != 0x0A && d == 0 && r == 0x10 && o == OP_GET) {
    if (data_len(q) < 1 || data(q)[0] != type) reply_(self, q, 0x19, 0, 0xF1, {}, now);
    else page_(self, q, fx.menu, now);
    return;
  }
  if (o == OP_SET) extra_sets++;
  plain_(fx, self, q, now);
}

void Sim::rx_dmp_(const View &q, uint32_t now) {
  const uint8_t d = dev(q), r = reg(q), o = op(q);
  const uint8_t *in = data(q);
  const size_t n = data_len(q);
  if (d == 0 && r == 0xF0 && (o & F_SET)) {
    bootloader_hits++;
    return;
  }
  if (rx_silent) return;
  if (d == 0x0A && r == 0x25 && o == OP_GET && n >= 2 && rx_drop_slot >= 0 && (int(in[0]) << 8 | in[1]) == rx_drop_slot)
    return;
  const bool set = o == OP_SET && (d == 0x0A || d == 0);
  const uint8_t set_run = d == 0x0A && r == 0x26 ? 0x29 : 0x39;  // receivers answer 39 (spec 4.2), learn mode 29 (6.4)
  bool refuse = set && rx_refuse_sets;
  if (set && rx_set_budget >= 0) {
    if (rx_set_budget == 0) refuse = true;
    else rx_set_budget--;
  }
  if (refuse) {
    if (d == 0x0A && r == 0x25) rx_slot_sets++;
    reply_(RX, q, set_run, 0, 0xF2, {}, now);
    return;
  }
  if (set && rx_ack_unapplied) {
    if (d == 0x0A && r == 0x25) rx_slot_sets++;
    reply_(RX, q, set_run, 0, 0, {}, now);
    return;
  }
  if (d == 0 && r == 0x0F && o == OP_GET) {  // information menu (spec 6.1)
    reply_(RX, q, 0x19, uint8_t(rx_fx_.menu.size()), 0, rx_fx_.menu, now);
    return;
  }
  if (d != 0 && d != 0x0A) return;  // devices of other nodes
  if (d == 0x0A && r == 0x40 && o == OP_GET) {
    rx_config_gets++;
    if (!after(now, config_silent_until)) return;
  }
  if (d == 0x0A && r == 0x40 && o == OP_SET) {  // configuration word (spec 6.6)
    rx_config_sets++;
    if (refuse_config_sets) {
      if (apply_refused_config_sets) vals_[key(1, d, r, 0)] = Bytes(in, in + n);  // refused, yet acted on (spec 4.3)
      reply_(RX, q, set_run, 0, 0xF2, {}, now);
      return;
    }
  }
  if (d == 0 || o == OP_INFO || (r != 0x20 && r != 0x25 && r != 0x26)) {
    plain_(rx_fx_, RX, q, now);
    return;
  }
  if (r == 0x25) {  // remote memory, spec 6.3
    if (o == OP_GET) {
      if (n < 2 || (size_t(in[0]) << 8 | in[1]) >= SLOTS) {
        reply_(RX, q, 0x19, 0, 0xF1, {}, now);
        return;
      }
      const size_t s = size_t(in[0]) << 8 | in[1];
      Bytes v{in[0], in[1]};
      v.insert(v.end(), slot(s), slot(s) + REC);
      reply_(RX, q, 0x01, uint8_t(v.size()), 0, v, now);
      return;
    }
    if (o == OP_SET) rx_slot_sets++;
    if (o == OP_SET && n == 2 + REC) {
      size_t s = size_t(in[0]) << 8 | in[1];
      if (s == 0xFFFF) {
        // First free slot, except that a Mode I record reuses a slot of the same remote and zeroes its others (spec 9.5).
        s = SLOTS;
        if (!(in[2 + 3] >> 4))
          for (size_t i = 0; i < SLOTS; i++) {
            if (slot_empty(slot(i), REC) || memcmp(slot(i), in + 2, 3)) continue;
            if (s == SLOTS) s = i;
            else std::fill_n(&slots_[i * REC], REC, 0);
          }
        if (s == SLOTS)
          for (s = 0; s < SLOTS && !slot_empty(slot(s), REC); s++) {
          }
      }
      if (s >= SLOTS) {
        reply_(RX, q, 0x39, 0, 0xF2, {}, now);
        return;
      }
      memcpy(&slots_[s * REC], in + 2, REC);
      reply_(RX, q, 0x39, 0, 0, {}, now);
      return;
    }
    reply_(RX, q, o & 0x7F, 0, 0xF2, {}, now);
    return;
  }
  if (r == 0x26) {  // learn mode, spec 6.4
    if (o == OP_SET && n >= 1) {
      if (in[0]) {
        rx_arms++;
        if (!learn_until_) {
          learn_next_ = now + 3000;  // the unstored remote is pressed a while later
          learn_sent_ = 0;
        }
        learn_until_ = now + 15000;
        learner_ = q.from();
      } else {
        learn_until_ = 0;
      }
      reply_(RX, q, 0x29, 0, 0, {}, now);
      return;
    }
    reply_(RX, q, 0x19, 0, 0xF1, {}, now);
    return;
  }
  // 0A/20, delete memory (spec 6.12): 01, 02 and FF wipe every slot after erase_ms, in the background (keys are not
  // modelled); 00 does nothing; other values are refused here (the spec leaves them undefined).
  if (o == OP_SET && n >= 1) {
    delete_hits++;
    const bool known = in[0] == 0x00 || in[0] == 0x01 || in[0] == 0x02 || in[0] == 0xFF;
    if (in[0] && known) erase_at_ = now + erase_ms + 1;
    reply_(RX, q, 0x39, 0, known ? 0 : 0xF2, {}, now);
    return;
  }
  reply_(RX, q, 0x19, 0, 0xF1, {}, now);
}

void Sim::set_pos_(int pos) {
  pos_ = pos;
  const Reg *e = find(cu_, 4, 0x11);
  if (!e || e->info.empty()) return;
  const size_t sz = e->info[0] & 0x7F;
  Bytes v(sz);
  for (size_t i = 0; i < sz; i++) v[i] = uint8_t(pos >> (8 * (sz - 1 - i)));
  vals_[key(0, 4, 0x11, 0)] = v;
  if (e->indexed) vals_[key(0, 4, 0x11, 1)] = v;
}

// 04/0F to a position in 04/11's counts: opening or closing, then the target's end state (spec 3.4: a partial ends as
// Stopped on this unit). At the open limit or 0 the end is Open or Closed.
void Sim::start_move_to_(int target, uint32_t now) {
  const int to = std::max(0, std::min(open_pos_, target));
  const uint8_t end = to >= open_pos_ ? 4 : to <= 0 ? 5 : 1;
  pos_from_ = pos_;
  pos_to_ = to;
  target_ = end;
  last_ = 0;
  if (to == pos_) {
    moving_ = false;
    state_ = end;
    event_(now, EVENTS, {0x04, 0x02, end, 0, 0, 0, 0, 0});
    return;
  }
  state_ = to > pos_ ? 2 : 3;
  moving_ = true;
  move_start_ = now;
  move_end_ = now + MOVE_MS;
  next_ev_ = now;
  event_(now, EVENTS, {0x04, 0x02, state_, 0, 0, 0, 0, 0});
}

void Sim::start_move_(uint8_t st, uint8_t target, uint32_t now) {
  pos_from_ = pos_;
  pos_to_ = target == 4 ? open_pos_ : target == 1 ? open_pos_ / 3 : 0;
  state_ = st;
  target_ = target;
  moving_ = true;
  move_start_ = now;
  move_end_ = now + MOVE_MS;
  next_ev_ = now;
  last_ = 0;
  event_(now, EVENTS, {0x04, 0x02, st, 0, 0, 0, 0, 0});
}

void Sim::cu_dep_(const View &v, uint32_t now) {
  const uint8_t *m = v.msg();
  const size_t n = v.msg_len();
  if (n < 4) return;
  uint8_t c = m[2], cause = CAUSE_BUS;
  if (m[0] == 0x0A) {  // receiver key frames (spec 3.6): Mode I acts as step-by-step, Mode II through this unit's list
    cause = CAUSE_RADIO;
    if (m[1] == 0x81 && m[2]) c = 0x01;
    else if (m[1] == 0x82 && m[2] < 16 && cu_.mode2[m[2]]) c = cu_.mode2[m[2]];
    else return;
  } else if (m[1] != 0x82) {
    return;  // hold-to-run is not supported here, like on some real units (spec 3.3)
  }
  // Input events "by command" (spec 7.1): Stop 136, close 132, open 131.
  const uint8_t by_command = c == 0x02 || (c == 0x01 && moving_) ? 136 : c == 0x04 || (c == 0x01 && state_ == 4) ? 132 : 131;
  event_(now, v.from(), {0x04, 0x02, by_command, cause, 0, 0, 0, 0});
  switch (c) {
    case 0x01:  // step-by-step: stop if moving, else the other way
      if (moving_) {
        moving_ = false;
        state_ = 1;
        event_(now, EVENTS, {0x04, 0x02, 1, cause, 0, 0, 0, 0});
      } else if (state_ == 4) {
        start_move_(3, 5, now);
      } else {
        start_move_(2, 4, now);
      }
      break;
    case 0x02:
      moving_ = false;
      state_ = 1;
      event_(now, EVENTS, {0x04, 0x02, 1, cause, 0, 0, 0, 0});
      break;
    case 0x03: start_move_(2, 4, now); break;
    case 0x05:  // partial open 1: to a third of the way, ending in state 1 like a mid-travel Stop (spec 3.4)
      start_move_(pos_ < open_pos_ / 3 ? 2 : 3, 1, now);
      break;
    case 0x04: start_move_(3, 5, now); break;
    default: break;
  }
}

void Sim::tick(uint32_t now) {
  rx_.feed(nullptr, 0, now, [&](const uint8_t *f, size_t len) { on_frame_(View{f, len}, now); },
           [](const char *, const uint8_t *, size_t) {});
  if (selftest_wait_ && !moving_) {  // spec 5.2: 1 measuring, then the result
    selftest_wait_ = false;
    vals_[key(0, 4, 0xDE, 0)] = {1};
    selftest_end_ = now + 1500;
  }
  if (selftest_end_ && after(now, selftest_end_)) {
    vals_[key(0, 4, 0xDE, 0)] = {selftest_result};
    selftest_end_ = 0;
  }
  if (erase_at_ && after(now, erase_at_)) {
    std::fill(slots_.begin(), slots_.end(), 0xFF);
    erase_at_ = 0;
  }
  if (search_end_ && after(now, search_end_)) {
    event_(now, EVENTS, {0x04, 0x02, search_done_, 0, 0, 0, 0, 0});
    search_end_ = 0;
    state_ = 5;
  }
  if (moving_ && cu_present) {  // a silent unit is not moving (cu_appears stops it)
    const uint32_t span = move_end_ - move_start_, t = now - move_start_;
    if (t >= span) {
      set_pos_(pos_to_);
      moving_ = false;
      state_ = target_;
      event_(now, EVENTS, {0x04, 0x02, state_, 0, 0, 0, 0, 0});
      Bytes &log = vals_[key(0, 4, 0xDA, 0)];  // manoeuvre log, most recent first (spec 8.2)
      log.insert(log.begin(), 0);
      log.resize(8);
      Bytes &cnt = vals_[key(0, 4, 0xB2, 0)];
      if (cnt.size() == 4) {
        const uint32_t c = be_value(cnt.data(), 4) + 1;
        cnt = {uint8_t(c >> 24), uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)};
      }
    } else {
      set_pos_(pos_from_ + (pos_to_ - pos_from_) * int(t) / int(span));
      if (after(now, next_ev_)) {  // movement event, spec 3.5
        next_ev_ = now + MOVE_EVENT_MS;
        event_(now, EVENTS, {0x04, 0x40, state_, uint8_t(pos_ >> 8), uint8_t(pos_), 0});
      }
    }
  }
  if (rx_search && !rx_bound_) {  // GET 04/00 to everyone every 10.5 s until a control unit answers (spec 6.10)
    if (!rx_search_next_) {
      rx_search_next_ = now + RX_SEARCH_MS;
    } else if (after(now, rx_search_next_)) {
      rx_search_next_ = now + RX_SEARCH_MS;
      const Bytes f = link::make_frame(link::BROADCAST, RX, link::DMP, dmp_get(4, 0));
      queue_(f, now);
      if (cu_present) {  // the simulated control unit hears it and answers
        on_frame_(View{f.data(), f.size()}, now);
        bind_(now);
      }
    }
  }
  if (!key_.empty() && after(now, key_end_)) {  // the release, spec 3.6
    queue_(link::make_frame({0x00, 0xFF}, RX, link::DEP, {0x0A, key_[1], 0x00, 0x00}), now);
    key_.clear();
  } else if (!key_.empty() && after(now, key_next_)) {
    key_next_ = now + 1050;
    queue_(link::make_frame({0x00, 0xFF}, RX, link::DEP, key_), now);
  }
  if (learn_until_ && after(now, learn_until_)) learn_until_ = 0;
  if (learn_serial && learn_until_ && learn_sent_ < 3 && after(now, learn_next_)) {
    learn_next_ = now + 700;
    learn_sent_++;
    bool stored = false;
    for (size_t i = 0; i < SLOTS && !stored; i++) {
      Remote r;
      stored = !slot_empty(slot(i), REC) && parse_record(slot(i), REC, r) && r.serial == learn_serial;
    }
    if (!stored) {  // learn mode reports an unstored remote only (spec 6.4): channel 2, counter 16
      const uint32_t s = learn_serial;
      queue_(link::make_frame(learner_, RX, link::DMP,
                              {0x0A, 0x26, 0x41, 0x08, 0x00, 0x20, uint8_t(s >> 16), uint8_t(s >> 8), uint8_t(s), 0x00,
                               0x10, 0x00, 0x00}),
             now);
    }
  }
}

bool Sim::poll(uint32_t now, Bytes &o) {
  if (out_.empty() || !after(now, out_.front().due)) return false;
  o = std::move(out_.front().raw);
  out_.pop_front();
  return true;
}

void Sim::press_key(uint8_t value, uint32_t now, bool mode2, uint32_t hold_ms) {
  const Bytes k{0x0A, uint8_t(mode2 ? 0x82 : 0x81), value, 0x80};
  key_ = k;
  key_next_ = now + 1050;
  key_end_ = now + hold_ms;
  queue_(link::make_frame({0x00, 0xFF}, RX, link::DEP, k), now);
  // The control unit hears the press; the simulator does not hear its own output.
  const Bytes f = link::make_frame(CU, RX, link::DEP, k);
  on_frame_(View{f.data(), f.size()}, now);
}

}  // namespace bust4::sim
