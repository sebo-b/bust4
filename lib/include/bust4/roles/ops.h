// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// One operation at a time per client, in the order asked. An operation is a chain of bus requests: each step is
// submitted from the previous step's callback. Single-threaded, like the Bus; callbacks run inside Bus calls.
//
// The protocol has no sequence numbers (spec 4.2): a late reply to an earlier identical request can be taken for the
// reply to the current one, for instance a slow reply to a read that was retried before a write, matched by the
// read-back after it. Matching narrows this (slot, index, page offset), it cannot rule it out.
#include <deque>
#include <functional>
#include <memory>
#include "bust4/transport/bus.h"

namespace bust4::roles {

// An operation of a client. Not a transport::Ticket: commands go straight to the bus and are cancelled there.
enum class OpId : uint32_t { NONE = 0 };

// The device answered with a non-zero status (spec 4.3). After a write this does not prove nothing changed (spec 9.3).
extern const char *const REFUSED;
// A dangerous register, a trigger, a menu action or a PIN change: the call must say confirmed.
extern const char *const NEEDS_CONFIRM;

// The read policy every client uses for its reads. Static, so the bus never points into a client.
const transport::ReadOnly &read_only();

class Ops {
 public:
  explicit Ops(transport::Bus &bus) : bus_(bus) {}
  // Withdraws the request on the bus; its callback never runs.
  ~Ops();
  // start runs when the operation's turn comes (at once if nothing runs); stop(why) runs instead if it is cancelled
  // while it waits. Every operation ends with done().
  OpId add(std::function<void()> start, std::function<void(const char *)> stop, uint32_t now);
  // Waiting: removed, stop(CANCELLED). Running: cancelled() turns true, and the request on the bus is withdrawn unless it
  // is a write whose frame has gone out: that one reports its real outcome.
  void cancel(OpId id);
  // Withdraws the running operation's request if its frame has not gone out yet (the step gets FAILED CANCELLED).
  void withdraw();
  bool cancelled() const { return cancelled_; }
  bool running() const { return cur_ != 0; }
  // Nothing running and nothing waiting.
  bool idle() const { return cur_ == 0 && q_.empty(); }
  // A step of the running operation; cb gets only the final event (DONE or FAILED). sent tells whether a frame went out.
  // A write withdrawn after its frame went out reports NO_ACK: its outcome is unknown. on_sent runs as its first frame
  // leaves.
  void submit(transport::Request r, const transport::Policy &p, std::function<void(const transport::Result &, bool sent)> cb,
              std::function<void()> on_sent = nullptr);
  // The running operation has reported: the next one starts.
  void done();
  uint32_t now() const { return now_; }
  void set_now(uint32_t now) { now_ = now; }

 private:
  struct Op {
    uint32_t id;
    std::function<void()> start;
    std::function<void(const char *)> stop;
  };
  void next_();

  transport::Bus &bus_;
  std::deque<Op> q_;
  uint32_t cur_{0}, next_id_{1};
  bool cancelled_{false}, starting_{false};
  transport::Ticket ticket_{0};  // the running operation's request on the bus
  bool ticket_write_{false}, ticket_sent_{false};
  uint32_t now_{0};
  std::shared_ptr<bool> alive_{std::make_shared<bool>(true)};  // callbacks still on the bus check it
};

using Next = std::function<void()>;
// An asynchronous loop: body(i, next) for i from i to n - 1, each calling next() once its step is over; then after(),
// also as soon as the running operation is cancelled.
void each(const Ops &ops, size_t i, size_t n, std::function<void(size_t, Next)> body, Next after);

}  // namespace bust4::roles
