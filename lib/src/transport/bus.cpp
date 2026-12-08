// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/transport/bus.h"
#include <algorithm>
#include <cstring>
#include "bust4/proto/safety.h"

namespace bust4::transport {

using link::View;
using namespace proto;

const char *const BUS_BUSY = "bus busy: not sent";
const char *const NO_REPLY = "no reply";
const char *const NO_ACK = "sent, no acknowledgement: outcome unknown, read it back";
const char *const INTERRUPTED = "interrupted by Stop";
const char *const DROPPED = "dropped by Stop";
// How long after a Stop left its echo may take to come back whole (a 15-byte frame is about 16 ms at 9600 baud).
static constexpr uint32_t STOP_ECHO_MS = 50;
const char *const BUS_RESET = "bus reset";
const char *const CANCELLED = "cancelled";
const char *const BAD_PAGES = "paged read did not advance: a partial value is no value";

static constexpr int MAX_PAGES = 32, PAGE_RETRIES = 2;

// ---------------- policies

const char *ReadOnly::check(const uint8_t *f, size_t n) const {
  if (is_stop(f, n)) return nullptr;
  if (!link::frame_ok(f, n)) return "not a valid frame";
  View v{f, n};
  if (!is_dmp(v)) return "read-only: not a register read";
  // A descriptor never carries the value, so INFO is free; a GET of a register with side effects or a secret is not.
  if (op(v) == OP_INFO) return nullptr;
  if (op(v) != OP_GET) return "read-only: not a register read";
  if (reg_flags(dev(v), reg(v)) & (NEVER_READ | SECRET)) return "read-only: register is never read or secret";
  return nullptr;
}

const char *AllowList::check(const uint8_t *f, size_t n) const {
  const char *ro = ReadOnly::check(f, n);
  if (!ro || !link::frame_ok(f, n)) return ro;
  View v{f, n};
  const uint8_t *m = v.msg();
  // run command, spec 3.1: <sender> 82 <command> <validity>
  if (v.proto() == link::DEP && v.msg_len() == 4 && m[1] == 0x82 &&
      std::find(commands_.begin(), commands_.end(), m[2]) != commands_.end())
    return nullptr;
  if (is_dmp(v) && op(v) == OP_SET)
    for (const auto &r : sets_)
      if (r.dev == dev(v) && r.reg == reg(v)) return nullptr;
  if (is_dmp(v) && op(v) == OP_GET && (reg_flags(dev(v), reg(v)) & (NEVER_READ | SECRET)) == SECRET)
    for (const auto &r : secret_gets_)
      if (r.dev == dev(v) && r.reg == reg(v)) return nullptr;
  return "not allowed by policy";
}

// ---------------- requests

Request Request::send(Bytes frame) {
  Request r;
  r.frame = std::move(frame);
  return r;
}

Request Request::exchange(Bytes frame, const Match &m, uint32_t wait_ms, int retries, bool collect) {
  Request r;
  r.kind = EXCHANGE;
  r.frame = std::move(frame);
  r.match = m;
  r.wait_ms = wait_ms;
  r.retries = retries;
  r.collect = collect;
  return r;
}

Request Request::read(Addr to, uint8_t dev, uint8_t reg, uint8_t op, Bytes data, size_t echo) {
  Request r;
  r.kind = READ;
  r.to = to;
  r.dev = dev;
  r.reg = reg;
  r.op = op;
  r.data = std::move(data);
  r.echo = std::min(echo, r.data.size());
  r.retries = PAGE_RETRIES;
  return r;
}

Request Request::read_index(Addr to, uint8_t dev, uint8_t reg, uint8_t idx) {
  return read(to, dev, reg, OP_GET, {idx, 0, 0}, 1);
}

Request Request::write(Addr to, uint8_t dev, uint8_t reg, Bytes value) {
  Request r;
  r.kind = WRITE;
  r.to = to;
  r.dev = dev;
  r.reg = reg;
  r.op = OP_SET;
  r.data = std::move(value);
  return r;
}

// ---------------- bus

struct Bus::Req {
  Ticket id{0};
  Request r;
  const Policy *policy{nullptr};
  Callback cb;
  bool stop{false}, motion{false};
  bool resend{false};  // the Stop sent again after a lost echo: not again
  uint32_t echo_due{0};  // a Stop in echo_: when it is sent again without its echo
  Bytes frame;  // the frame to send next
  Match m;      // what answers it
  int tries{0};  // tries left after the next one
  uint8_t off{0};
  int page{0};
  uint8_t status{0};
  Bytes value;
  std::vector<Bytes> replies;
  bool waiting{false};  // its busy clock runs
  uint32_t wait_from{0};
};

// Frames that can move the automation: run commands other than the exact Stop, hold-to-run, and receiver key frames
// a raw sender may replay (spec 3.1, 3.3, 3.6), whatever the sender byte, and the SETs below.
static bool is_motion(const Bytes &f) {
  if (!link::frame_ok(f.data(), f.size()) || is_stop(f.data(), f.size())) return false;
  View v{f.data(), f.size()};
  const uint8_t *p = f.data();
  const size_t n = f.size();
  // Read as the floor reads them (dep_like, dmp_set_like): a raw frame with an undefined PROTO is still dropped.
  // Go to position starts an ordinary manoeuvre (spec 5.2); 04/0B position learning moves the gate, 04/0A device
  // search and 04/0C erasing act at once (spec 9.1): a Stop drops them too.
  for (uint8_t r : {0x0F, 0x0A, 0x0B, 0x0C})
    if (dmp_set_like(p, n, 0x04, r)) return true;
  const uint8_t c = v.msg_len() >= 2 ? v.msg()[1] : 0;
  return dep_like(p) && (c == 0x81 || c == 0x82 || c == 0xC1);
}

// Only a DMP GET or INFO request may be sent again: a lost collision is harmless for a read, a repeated SET or
// command may act twice (spec 2.4).
static bool repeatable(const Bytes &f) {
  if (!link::frame_ok(f.data(), f.size())) return false;
  View v{f.data(), f.size()};
  return is_dmp(v) && is_request(v) && (op(v) == OP_GET || op(v) == OP_INFO);
}

// A reply of the request's op family (spec 4.2) that answers this request and not an older one.
static bool reply_fits(const Match &m, const View &v) {
  const uint8_t run = op(v);
  if (run & F_EVT) return false;
  if (m.op && bool(m.op & F_SET) != bool(run & F_SET)) return false;
  if ((m.op & F_SET) && (run & (F_ACK | F_FIN)) != (F_ACK | F_FIN)) return false;  // 29, or 39 on receivers (spec 4.2)
  if (m.op == OP_INFO && (run & (F_GET | F_ACK)) != F_ACK) return false;
  if (m.op == OP_GET && !(run & F_GET) && (run & F_ACK)) return false;
  // An error reply has no data to compare. Otherwise a late answer for another slot, index or page must not pass.
  // Some firmware answers a single value with end one too high (spec 4.2): its descriptor size vouches for it.
  const bool sized = m.size >= 0 && (run & F_FIN) && data_len(v) == size_t(m.size);
  if (status(v) == 0 && m.off >= 0 && off(v) != uint8_t(m.off + data_len(v)) && !sized) return false;
  return status(v) != 0 ||
         (data_len(v) >= m.echo.size() && std::equal(m.echo.begin(), m.echo.end(), data(v)));
}

Bus::Bus(Addr me) : me_(me) {}
Bus::~Bus() = default;

// ---------------- events

void Bus::emit_(const Req &r, Result::Event e, const char *err) {
  Result res;
  res.event = e;
  res.ticket = r.id;
  res.error = err;
  res.status = r.status;
  if (e == Result::DONE) {
    res.value = r.value;
    res.replies = r.replies;
  }
  out_.emplace_back(r.cb, std::move(res));
}

void Bus::flush_() {
  if (flushing_) return;  // a callback called back into the bus: the outer loop delivers what it added
  flushing_ = true;
  while (!out_.empty()) {
    auto e = std::move(out_.front());
    out_.pop_front();
    if (e.first) e.first(e.second);
  }
  flushing_ = false;
}

void Bus::finish_(std::unique_ptr<Req> r, const char *err) {
  if (err && r->r.kind == Request::READ) r->value.clear();  // a partial value is no value
  emit_(*r, err ? Result::FAILED : Result::DONE, err);
}

void Bus::end_cur_(const char *err) {
  st_ = St::READY;
  abort_after_tx_ = nullptr;
  finish_(std::move(cur_), err);
}

// ---------------- frames

// The frame and the match for a request's next page, or its only frame.
void Bus::build_(Req &q) {
  const Request &r = q.r;
  if (r.kind == Request::SEND || r.kind == Request::EXCHANGE) {
    q.frame = r.frame;
    q.m = r.match;
    if (!q.m.me) q.m.me = me_;
    return;
  }
  q.frame = link::make_frame(r.to, me_, link::DMP, dmp_request(r.dev, r.reg, r.op, q.off, r.data));
  q.m = Match{};
  q.m.use_from = !(r.to == link::BROADCAST);
  q.m.from = r.to;
  q.m.dmp = true;
  q.m.dev = r.dev;
  q.m.reg = r.reg;
  q.m.op = r.op;
  q.m.me = me_;
  if (r.kind == Request::READ) {
    if (!q.off) q.m.echo.assign(r.data.begin(), r.data.begin() + r.echo);  // only the first page repeats it
    // shortcut: the first page of an echoed read is matched by its echo, not its end offset; no tested reply shows how
    // end counts the echo. Later pages carry no echo, so they must pass the offset check. Check both once a tested
    // reply shows it.
    if (!r.echo || q.off) q.m.off = q.off;
    if (!q.off && r.size) q.m.size = int(r.echo + r.size);
  }
}

Bus::Req *Bus::candidate_() const {
  if (cur_) return st_ == St::READY ? cur_.get() : nullptr;
  return q_.empty() ? nullptr : q_.front().get();
}

bool Bus::line_free_(uint32_t now) const {
  return !in_tx_ && (!heard_ || now - last_rx_ >= QUIET_MS) && (!spoke_ || now - last_tx_end_ >= TX_GAP_MS);
}

// ---------------- host side

void Bus::feed(const uint8_t *b, size_t n, uint32_t now) {
  now_ = now;
  step_(now);  // a deadline that has passed wins over a reply framed now
  if (n) {
    heard_ = true;
    last_rx_ = now;
  }
  rx_.feed(
      b, n, now, [&](const uint8_t *f, size_t len) { on_frame_(f, len, now); },
      [&](const char *, const uint8_t *j, size_t len) {
        n_.bad++;
        if (tap_) tap_('!', j, len, now);
      });
  echo_due_(now);
  step_(now);
  flush_();
}

void Bus::on_frame_(const uint8_t *f, size_t n, uint32_t now) {
  View v{f, n};
  // Our own address as FROM is our own traffic heard back (spec 2.4): dropped, never a reply.
  if (v.from().same_node(me_)) {
    n_.echo++;
    for (auto it = echo_.begin(); it != echo_.end(); ++it)
      if ((*it)->frame.size() == n && std::equal(f, f + n, (*it)->frame.begin())) {
        auto q = std::move(*it);
        echo_.erase(it);
        finish_(std::move(q), nullptr);
        break;
      }
    if (tap_) tap_('=', f, n, now);
    return;
  }
  n_.rx++;
  if (tap_) tap_('<', f, n, now);
  if (!cur_ || st_ != St::WAIT) return;
  const Match &m = cur_->m;
  if (!v.to().same_node(*m.me) || (is_dmp(v) && is_request(v))) return;
  if (m.use_from && !v.from().same_node(m.from)) return;
  if (m.dmp && !(is_dmp(v) && dev(v) == m.dev && reg(v) == m.reg && reply_fits(m, v))) return;
  switch (cur_->r.kind) {
    case Request::EXCHANGE:
      cur_->replies.emplace_back(f, f + n);
      if (!cur_->r.collect) end_cur_(nullptr);
      break;
    case Request::WRITE:
      cur_->status = status(v);
      end_cur_(nullptr);
      break;
    case Request::READ: page_done_(v, now); break;
    case Request::SEND: break;
  }
}

void Bus::page_done_(const View &v, uint32_t now) {
  Req &q = *cur_;
  q.status = status(v);
  if (q.status != 0 && q.status != 0xF0) {
    q.value.clear();
    end_cur_(nullptr);
    return;
  }
  if (q.status == 0xF0) {  // F0 is the whole answer (spec 4.5): its data, if any, is the caller's to reject, never paged
    q.value.assign(data(v), data(v) + data_len(v));
    end_cur_(q.page ? BAD_PAGES : nullptr);
    return;
  }
  q.value.insert(q.value.end(), data(v), data(v) + data_len(v));
  if (op(v) & F_FIN) {
    end_cur_(nullptr);
    return;
  }
  // More was promised: the next page starts at end, which must move forward.
  if (!data_len(v) || off(v) <= q.off || ++q.page >= MAX_PAGES) {
    end_cur_(BAD_PAGES);
    return;
  }
  q.off = off(v);
  q.tries = q.r.retries;
  build_(q);
  st_ = St::READY;
  q.waiting = true;
  q.wait_from = now;
}

bool Bus::poll_tx(uint32_t now, Bytes &frame) {
  now_ = now;
  step_(now);
  rx_.feed(nullptr, 0, now, [&](const uint8_t *f, size_t len) { on_frame_(f, len, now); },
           [&](const char *, const uint8_t *j, size_t len) {
             n_.bad++;
             if (tap_) tap_('!', j, len, now);
           });
  echo_due_(now);
  for (;;) {
    step_(now);
    // Callbacks first: one may revoke a policy or submit a Stop, so the choice below sees their effect. From the final
    // check until the frame is returned no callback runs.
    flush_();
    Req *c = candidate_();
    if (!c || !line_free_(now)) return false;
    if (!cur_) {
      cur_ = std::move(q_.front());
      q_.pop_front();
    }
    // The wait can outlast the permission the request was queued with.
    const char *why = never_send(c->frame.data(), c->frame.size(), c->policy->lifts_protected());
    if (!why) why = c->policy->check(c->frame.data(), c->frame.size());
    if (why) {
      end_cur_(why);
      continue;
    }
    // Motion asked for after a Stop to the same unit (or to all), now going out: that Stop is not sent again after it,
    // which could countermand it. Checked at handoff, so a motion withdrawn or refused before it leaves keeps the
    // Stop's check on, as does anything else (a read, a write that moves nothing, traffic to another unit).
    if (c->motion) {
      const Addr to = View{c->frame.data(), c->frame.size()}.to();
      for (auto it = echo_.begin(); it != echo_.end();) {
        // Both reach a node when series and endpoint each match or either is the wildcard (spec 2.3)
        const Addr st = View{(*it)->frame.data(), (*it)->frame.size()}.to();
        const uint8_t se = st.e & 0x7F, te = to.e & 0x7F;
        if ((st.a == to.a || st.a == 0xFF || to.a == 0xFF) && (se == te || se == 0x7F || te == 0x7F)) {
          auto d = std::move(*it);
          it = echo_.erase(it);
          finish_(std::move(d), nullptr);
        } else {
          ++it;
        }
      }
    }
    st_ = St::TX;
    c->waiting = false;
    in_tx_ = true;
    tx_frame_ = c->frame;
    frame = c->frame;
    return true;
  }
}

void Bus::sent(uint32_t now) {
  now_ = now;
  if (!in_tx_) return;
  in_tx_ = false;
  spoke_ = true;
  last_tx_end_ = now;
  n_.tx++;
  if (tap_) tap_('>', tx_frame_.data(), tx_frame_.size(), now);
  if (cur_ && st_ == St::TX) {
    emit_(*cur_, Result::SENT);
    if (abort_after_tx_) {
      end_cur_(abort_after_tx_);
    } else if (cur_->stop && !cur_->resend && n_.echo > 0) {
      // A collision loses the frame and the line carries no other arbitration than the echo (spec 2.4): on a line that
      // has echoed before, a Stop whose echo does not come back intact is sent once more (a repeated Stop does no
      // harm). It stays open until then, so its policy lives as long as it may be sent.
      cur_->echo_due = now + STOP_ECHO_MS;
      echo_.push_back(std::move(cur_));
      st_ = St::READY;
    } else if (cur_->r.kind == Request::SEND) {
      end_cur_(nullptr);
    } else {
      st_ = St::WAIT;
      deadline_ = now + cur_->r.wait_ms;
    }
  }
  step_(now);
  flush_();
}

void Bus::tick(uint32_t now) {
  now_ = now;
  step_(now);
  rx_.feed(nullptr, 0, now, [&](const uint8_t *f, size_t len) { on_frame_(f, len, now); },
           [&](const char *, const uint8_t *j, size_t len) {
             n_.bad++;
             if (tap_) tap_('!', j, len, now);
           });
  echo_due_(now);
  step_(now);
  flush_();
}

// The Stop's echo is judged only after the bytes at hand were deframed: a host that stalled past the due time may still
// hold the intact echo in its input (see feed, tick, poll_tx).
void Bus::echo_due_(uint32_t now) {
  for (auto it = echo_.begin(); it != echo_.end();) {
    if (int32_t(now - (*it)->echo_due) < 0) {
      ++it;
      continue;
    }
    auto q = std::move(*it);
    it = echo_.erase(it);
    n_.stop_resent++;
    q->resend = true;
    q->waiting = true;
    q->wait_from = now;
    auto pos = std::find_if(q_.begin(), q_.end(), [](const std::unique_ptr<Req> &x) { return !x->stop; });
    q_.insert(pos, std::move(q));
    // As any Stop: the exchange holding the bus gives way (once its frame has left)
    if (cur_ && cur_->r.kind != Request::SEND) {
      if (st_ == St::TX) {
        if (!abort_after_tx_) abort_after_tx_ = INTERRUPTED;
      } else {
        end_cur_(INTERRUPTED);
      }
    }
  }
}

// Timeouts: the reply wait of the request on the bus, and the busy clock of the next one to transmit.
void Bus::step_(uint32_t now) {
  // A host stall (the engine not called) is not busy time: a Stop's clock starts again after one, so the frames that
  // came in during it, fed before the next poll_tx, cannot run it out (a moving gate's events, spec 3.4-3.5).
  constexpr uint32_t STALL_MS = 20;
  const bool stalled = stepped_ && now - last_step_ > STALL_MS;
  last_step_ = now;
  stepped_ = true;
  if (cur_ && st_ == St::WAIT && int32_t(now - deadline_) >= 0) {
    Req &q = *cur_;
    if (q.r.collect) {
      end_cur_(q.replies.empty() ? NO_REPLY : nullptr);  // a window with no replies is the answer: no retry
    } else {
      n_.timeouts++;
      if (q.tries > 0) {
        q.tries--;
        st_ = St::READY;
        q.waiting = true;
        q.wait_from = now;
      } else {
        end_cur_(q.r.kind == Request::WRITE ? NO_ACK : NO_REPLY);
      }
    }
  }
  while (Req *c = candidate_()) {
    if (!c->waiting || (stalled && c->stop)) {
      c->waiting = true;
      c->wait_from = now;
    }
    if (now - c->wait_from < (c->stop ? BUSY_STOP_MS : BUSY_MS)) break;
    // The clock counts from when the request became next, so a host that stalls runs it out on a quiet line: a Stop
    // on a free line goes out on the next poll_tx instead (late, not dropped).
    if (c->stop && line_free_(now)) break;
    // Running out of time is not permission to talk over someone.
    n_.busy++;
    // Nothing went out, so asking again is safe. With retries the wait can add up to more than BUSY_MS: the caller
    // asked for it.
    if (c->tries > 0) {
      c->tries--;
      c->wait_from = now;
      break;
    }
    if (cur_) {
      end_cur_(BUS_BUSY);
    } else {
      auto q = std::move(q_.front());
      q_.pop_front();
      finish_(std::move(q), BUS_BUSY);
    }
  }
}

uint32_t Bus::next_deadline(uint32_t now) const {
  int32_t d = int32_t(MAX_WAIT_MS);  // idle
  auto at = [&](uint32_t t) { d = std::min(d, std::max<int32_t>(0, int32_t(t - now))); };
  if (cur_ && st_ == St::WAIT) at(deadline_);
  for (const auto &q : echo_) at(q->echo_due);
  if (const Req *c = candidate_()) {
    if (line_free_(now)) return now;
    const uint32_t limit = c->stop ? BUSY_STOP_MS : BUSY_MS;
    at(c->waiting ? c->wait_from + limit : now + limit);
    if (!in_tx_) {  // the line frees at the later of the quiet and gap deadlines
      int32_t free_in = 0;
      if (heard_) free_in = std::max(free_in, int32_t(last_rx_ + QUIET_MS - now));
      if (spoke_) free_in = std::max(free_in, int32_t(last_tx_end_ + TX_GAP_MS - now));
      at(now + uint32_t(free_in));
    }
  }
  return now + uint32_t(d);
}

void Bus::reset(uint32_t now) {
  now_ = now;
  if (cur_) end_cur_(BUS_RESET);
  while (!q_.empty()) {
    auto q = std::move(q_.front());
    q_.pop_front();
    finish_(std::move(q), BUS_RESET);
  }
  rx_ = link::Deframer{};
  in_tx_ = false;  // the port was reopened: nothing of ours is on the wire
  // nor a Stop of before to check: they did go out
  for (auto &q : echo_) finish_(std::move(q), nullptr);
  echo_.clear();
  flush_();
}

// ---------------- requests

Ticket Bus::submit(Request r, const Policy &p, Callback cb, uint32_t now) {
  now_ = now;
  auto q = std::make_unique<Req>();
  q->r = std::move(r);
  q->policy = &p;
  q->cb = std::move(cb);
  q->r.wait_ms = std::min(q->r.wait_ms, MAX_WAIT_MS);
  build_(*q);
  q->stop = is_stop(q->frame.data(), q->frame.size());
  if (q->stop) q->r.kind = Request::SEND;  // a Stop waits for nothing and is never repeated
  q->tries = q->r.kind != Request::SEND && repeatable(q->frame) ? std::max(q->r.retries, 0) : 0;
  const char *why = q->r.kind == Request::READ && q->r.op != OP_GET && q->r.op != OP_INFO
                        ? "a read is a GET or an INFO"
                        : never_send(q->frame.data(), q->frame.size(), p.lifts_protected());
  if (!why) why = p.check(q->frame.data(), q->frame.size());
  if (why) {
    finish_(std::move(q), why);
    flush_();
    return 0;
  }
  q->id = next_ticket_++;
  if (!next_ticket_) next_ticket_ = 1;
  q->motion = is_motion(q->frame);
  const Ticket id = q->id;
  emit_(*q, Result::QUEUED);
  if (!q->stop) {
    q_.push_back(std::move(q));
  } else {
    stops_++;
    // Stop first: the exchange on the bus gives it up (once its frame has left), queued motion is dropped.
    if (cur_ && cur_->r.kind != Request::SEND) {
      if (st_ == St::TX) abort_after_tx_ = INTERRUPTED;
      else end_cur_(INTERRUPTED);
    }
    for (auto it = q_.begin(); it != q_.end();) {
      if ((*it)->motion) {
        auto d = std::move(*it);
        it = q_.erase(it);
        finish_(std::move(d), DROPPED);
      } else {
        if (!(*it)->stop) (*it)->waiting = false;  // no longer next in line: its busy clock restarts when it is
        ++it;
      }
    }
    q->waiting = true;
    q->wait_from = now;
    auto pos = std::find_if(q_.begin(), q_.end(), [](const std::unique_ptr<Req> &x) { return !x->stop; });
    q_.insert(pos, std::move(q));
  }
  step_(now);
  flush_();
  return id;
}

void Bus::cancel(Ticket t) {
  for (auto it = echo_.begin(); it != echo_.end(); ++it)
    if ((*it)->id == t) {
      auto d = std::move(*it);
      echo_.erase(it);
      finish_(std::move(d), CANCELLED);
      break;
    }
  if (cur_ && cur_->id == t) {
    if (st_ == St::TX) abort_after_tx_ = CANCELLED;
    else end_cur_(CANCELLED);
  }
  for (auto it = q_.begin(); it != q_.end(); ++it)
    if ((*it)->id == t) {
      auto d = std::move(*it);
      q_.erase(it);
      finish_(std::move(d), CANCELLED);
      break;
    }
  flush_();
}

}  // namespace bust4::transport
