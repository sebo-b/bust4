// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Control-unit emulator, for a receiver on a bus with no control unit: answers the receiver's type broadcast and sends
// state events (spec 6.10, 3.4). Its bus must use the control unit's address, 00 03. It listens first and never
// transmits while a real control unit may be there.
// Destroying it withdraws its frames on the bus; do not destroy it from inside one of its own callbacks.
#include <deque>
#include <functional>
#include <memory>
#include "bust4/transport/bus.h"

namespace bust4::roles {

class Emulator {
 public:
  enum class Mode : uint8_t { IDLE, LISTENING, RUNNING, REFUSED };
  // type: the automation type it answers with (spec 5.2, 04/00). listen_ms: silence before the first frame, longer than
  // the receiver's 10.5 s search period (spec 6.10). echo: the port hears its own frames (one wire, spec 1.1); false on
  // separate TX and RX lines, where any frame from our address is someone else's.
  explicit Emulator(transport::Bus &bus, uint8_t type = 0x03, uint32_t listen_ms = 12000, bool echo = true);
  ~Emulator();
  // The receiver this emulator serves: its answer to the probe is not a control unit (spec 4.5).
  void set_receiver(link::Addr a) {
    receiver_ = a;
    has_receiver_ = true;
  }
  // False, and nothing happens, unless the bus's own address is the control unit's, 00 03. Starts the listen window
  // with one probe, GET 04/00 to FF FF (spec 4.5) from the tool address 50 90 (spec 2.3), the only frame before the
  // window ends. A control unit answers it to 50 90: refused, whatever the answer's address (00 03 is only the factory
  // default, spec 2.3). The probe's own echo comes from 50 90 and is ignored. A probe the bus could not send
  // (a busy line) is submitted again; RUNNING needs the window over and the probe sent at least a reply timeout
  // (spec 2.4) ago.
  bool start(uint32_t now);
  // The state to report (spec 7.1). Sent when it changes, after each type request and every 60 s; nothing before the
  // first call.
  void set_state(uint8_t state, uint32_t now);
  // Feed every frame the bus taps. A frame from our own address that we did not send, a type reply (04/00) to anyone,
  // or a state or movement event (spec 3.4, 3.5) from any other address, means a real control unit: the emulator stops for good and calls
  // on_refused. Our own frames are known from the '>' tap, so the host calls
  // Bus::sent() before it feeds the echo of that frame.
  void tap(char dir, const uint8_t *f, size_t n, uint32_t now);
  void tick(uint32_t now);
  uint32_t next_deadline(uint32_t now) const;
  Mode mode() const { return mode_; }
  std::function<void()> on_refused;

  // Exactly the frames it sends: the type reply 04 00 19 01 00 <type>, the state event 04 02 <state> 00 00 00 to
  // FF FF, and the probe 04 00 99 00 00 to FF FF from 50 90.
  class Frames : public transport::Policy {
   public:
    explicit Frames(uint8_t type) : type_(type) {}
    const char *check(const uint8_t *f, size_t n) const override;

   private:
    uint8_t type_;
  };

 private:
  void send_(const link::Bytes &f, uint32_t now, bool probe = false);
  link::Addr receiver_{};
  bool has_receiver_{false};
  void send_state_(uint32_t now);
  void refuse_();

  transport::Bus &bus_;
  Frames policy_;
  uint8_t type_;
  uint32_t listen_ms_;
  bool echo_;
  Mode mode_{Mode::IDLE};
  uint32_t start_{0}, last_state_{0};
  bool probe_due_{false}, probed_{false};  // probe to submit again; probe on the wire at probe_at_
  uint32_t probe_at_{0};
  bool has_state_{false};
  uint8_t state_{0};
  struct Mine {
    link::Bytes f;
    uint32_t at;
  };
  std::deque<Mine> mine_;  // frames we sent, until their echo comes back
  std::deque<transport::Ticket> pending_;
  std::shared_ptr<bool> alive_{std::make_shared<bool>(true)};
};

}  // namespace bust4::roles
