// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/roles/ops.h"

namespace bust4::roles {

using transport::Result;

const char *const REFUSED = "refused by the device";
const char *const NEEDS_CONFIRM = "dangerous register, trigger, menu action or PIN change: needs confirmation";

const transport::ReadOnly &read_only() {
  static const transport::ReadOnly ro;
  return ro;
}

Ops::~Ops() {
  *alive_ = false;
  q_.clear();
  if (ticket_) bus_.cancel(ticket_);
}

OpId Ops::add(std::function<void()> start, std::function<void(const char *)> stop, uint32_t now) {
  now_ = now;
  const uint32_t id = next_id_++;
  if (!next_id_) next_id_ = 1;
  q_.push_back({id, std::move(start), std::move(stop)});
  next_();
  return OpId(id);
}

void Ops::next_() {
  if (starting_) return;  // an operation that ended inside its own start: the loop below picks up the next
  starting_ = true;
  while (!cur_ && !q_.empty()) {
    Op op = std::move(q_.front());
    q_.pop_front();
    cur_ = op.id;
    cancelled_ = false;
    op.start();
  }
  starting_ = false;
}

void Ops::done() {
  cur_ = 0;
  ticket_ = 0;
  next_();
}

void Ops::withdraw() {
  if (ticket_ && !ticket_sent_) bus_.cancel(ticket_);
}

void Ops::cancel(OpId op) {
  const uint32_t id = uint32_t(op);
  if (id && id == cur_) {
    if (cancelled_) return;
    cancelled_ = true;
    if (ticket_ && (!ticket_write_ || !ticket_sent_)) bus_.cancel(ticket_);
    return;
  }
  for (auto it = q_.begin(); it != q_.end(); ++it)
    if (it->id == id) {
      Op o = std::move(*it);
      q_.erase(it);
      o.stop(transport::CANCELLED);
      return;
    }
}

void Ops::submit(transport::Request r, const transport::Policy &p, std::function<void(const Result &, bool)> cb,
                 std::function<void()> on_sent) {
  const bool write = r.kind == transport::Request::WRITE || r.kind == transport::Request::SEND;
  auto sent = std::make_shared<bool>(false);
  // The ticket is taken from QUEUED, which arrives inside submit: a later step submitted from cb must not be
  // overwritten by this call returning.
  bus_.submit(
      std::move(r), p,
      [this, alive = alive_, cb = std::move(cb), on_sent = std::move(on_sent), sent, write](const Result &res) {
        if (!*alive) return;
        if (res.event == Result::QUEUED) {
          ticket_ = res.ticket;
          ticket_write_ = write;
          ticket_sent_ = false;
          return;
        }
        if (res.event == Result::SENT) {
          if (!*sent && on_sent) on_sent();
          *sent = true;
          if (ticket_ == res.ticket) ticket_sent_ = true;
          return;
        }
        if (ticket_ == res.ticket) ticket_ = 0;
        now_ = bus_.now();
        if (write && *sent && res.error == transport::CANCELLED) {  // it left before the bus could drop it
          Result unknown = res;
          unknown.error = transport::NO_ACK;
          return cb(unknown, true);
        }
        cb(res, *sent);
      },
      now_);
}

namespace {
struct Each {
  const Ops &ops;
  size_t i, n;
  std::function<void(size_t, Next)> body;
  Next after;
  bool looping{false}, again{false};
};

// A trampoline: a step that calls next() synchronously returns to the loop here instead of nesting a level, so the
// stack stays flat whatever the index count (it comes from the device's descriptor).
void run(const std::shared_ptr<Each> &s) {
  if (s->looping) {
    s->again = true;
    return;
  }
  s->looping = true;
  do {
    s->again = false;
    if (s->i >= s->n || s->ops.cancelled()) {
      s->looping = false;
      Next after = std::move(s->after);
      return after();
    }
    const size_t i = s->i++;
    s->body(i, [s] { run(s); });
  } while (s->again);
  s->looping = false;
}
}  // namespace

void each(const Ops &ops, size_t i, size_t n, std::function<void(size_t, Next)> body, Next after) {
  run(std::make_shared<Each>(Each{ops, i, n, std::move(body), std::move(after)}));
}

}  // namespace bust4::roles
