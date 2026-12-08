// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Sans-I/O bus engine: one transmit queue (Stop first), quiet-line access, echo filter, reply matching, paged reads.
// Single-threaded: no threads, locks, sleeps or clocks inside. The host owns the wire and passes the time in ms.
// Callbacks run inside feed, poll_tx, sent, tick, submit, cancel and reset, on the caller's thread, after the bus has
// updated its state, so a callback may call submit or cancel.
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>
#include "bust4/link/frame.h"
#include "bust4/proto/dmp.h"

namespace bust4::transport {

using link::Addr;
using link::Bytes;

// Failure reasons. Compare by pointer.
extern const char *const BUS_BUSY;     // the line never went quiet: nothing was sent, asking again is safe
extern const char *const NO_REPLY;     // sent, no matching reply after all tries
extern const char *const NO_ACK;       // a SET went out and was not acknowledged
extern const char *const INTERRUPTED;  // a Stop took the bus while this waited for its reply
extern const char *const DROPPED;      // a queued motion command removed by a Stop
extern const char *const BUS_RESET;    // reset() was called
extern const char *const CANCELLED;    // cancel() was called
extern const char *const BAD_PAGES;    // a paged read whose offset did not advance, or over 32 pages

// Line discipline (spec 2.4): quiet line before sending, spacing between our own frames, how long to wait for the line.
// TX_GAP_MS deviates from spec 2.4, which recommends at least 100 ms between requests: 20 ms keeps a Stop behind a
// read short. Not TESTED against that recommendation under load.
constexpr uint32_t QUIET_MS = 3, TX_GAP_MS = 20, BUSY_MS = 100, BUSY_STOP_MS = 1000, REPLY_MS = 500;
// Longest reply wait a request may ask for; longer ones are cut to it, so deadline arithmetic stays in range.
constexpr uint32_t MAX_WAIT_MS = 60000;

// Who may send what. nullptr allows the frame, otherwise the reason it is refused. Checked at submit and again when the
// frame is handed out, so check() may change its answer while a request waits.
class Policy {
 public:
  virtual ~Policy() = default;
  virtual const char *check(const uint8_t *f, size_t n) const = 0;
  // True lifts the protected class of the never-send floor (proto::never_send) for this policy's frames. Only a raw-send
  // policy may; the absolute class stays refused whatever this says.
  virtual bool lifts_protected() const { return false; }
};

// DMP GET and INFO requests, except GETs of registers flagged NEVER_READ or SECRET, and the exact Stop (spec 3.2).
// INFO stays allowed on those registers: a descriptor carries no value.
class ReadOnly : public Policy {
 public:
  const char *check(const uint8_t *f, size_t n) const override;
};

// ReadOnly, plus the listed run commands (spec 3.1, by command code), SETs of the listed registers, and GETs of the
// listed SECRET registers (a PIN or key read the owner allows; a NEVER_READ register stays refused).
// Values are not checked here: validating them against the descriptor (spec 4.4) is the job of the client that owns
// the descriptor.
class AllowList : public ReadOnly {
 public:
  struct Reg {
    uint8_t dev, reg;
  };
  AllowList(std::vector<uint8_t> commands, std::vector<Reg> sets, std::vector<Reg> secret_gets = {})
      : commands_(std::move(commands)), sets_(std::move(sets)), secret_gets_(std::move(secret_gets)) {}
  const char *check(const uint8_t *f, size_t n) const override;

 private:
  std::vector<uint8_t> commands_;
  std::vector<Reg> sets_, secret_gets_;
};

// Which received frames answer an exchange. A reply is addressed to `me` (endpoint bit 7 ignored, spec 2.3) and is not
// a DMP request. Optional narrowing below. A default Match takes any such frame: meant for raw sends that collect
// whatever answers.
struct Match {
  Addr from{};
  bool use_from{false};
  bool dmp{false};  // must be DMP for dev/reg
  uint8_t dev{0}, reg{0};
  uint8_t op{0};    // the request's op: the reply must be of its family (spec 4.2). 0 = any
  Bytes echo;       // data a good reply starts with: the slot or index asked for
  int off{-1};      // page asked for: a good reply ends at off + its data length (spec 4.2). -1 = not checked
  int size{-1};     // a final reply with exactly this much data passes whatever its end says (spec 4.2). -1 = none
  std::optional<Addr> me;  // the reply's TO; by default the bus's own address
};

struct Request {
  enum Kind : uint8_t { SEND, EXCHANGE, READ, WRITE };
  Kind kind{SEND};
  Bytes frame;  // SEND, EXCHANGE: the whole frame
  Match match;  // EXCHANGE
  uint32_t wait_ms{REPLY_MS};  // at most MAX_WAIT_MS
  int retries{0};       // extra tries after no reply or a busy line; only for DMP GET and INFO frames (spec 2.4)
  bool collect{false};  // EXCHANGE: gather every match for the whole wait instead of the first
  Addr to{};            // READ, WRITE
  uint8_t dev{0}, reg{0}, op{proto::OP_GET};
  Bytes data;           // READ: request data, repeated on every page; WRITE: the value
  size_t echo{0};       // READ: how many leading data bytes the reply must repeat (indexed and slot reads)
  size_t size{0};       // READ: the value's size from its descriptor, 0 unknown: a single final reply of that size
                        // passes with a wrong end (spec 4.2, MC800 CHA00b)

  // Send only: commands, broadcasts, raw frames. A Stop is always send-only, whatever kind it is submitted as.
  static Request send(Bytes frame);
  // With a default Match, any non-request frame addressed to us answers it.
  static Request exchange(Bytes frame, const Match &m, uint32_t wait_ms = REPLY_MS, int retries = 0, bool collect = false);
  // Paged GET or INFO (spec 4.2), up to 32 pages, 2 retries per page. Any other op is refused at submit.
  static Request read(Addr to, uint8_t dev, uint8_t reg, uint8_t op = proto::OP_GET, Bytes data = {}, size_t echo = 0);
  // Indexed GET, spec 4.4: data <idx> 00 00, the reply repeats <idx>.
  static Request read_index(Addr to, uint8_t dev, uint8_t reg, uint8_t idx);
  // One SET, never retried. The value is not validated here (see AllowList).
  static Request write(Addr to, uint8_t dev, uint8_t reg, Bytes value);
};

using Ticket = uint32_t;

struct Result {
  enum Event : uint8_t { QUEUED, SENT, DONE, FAILED };
  Event event{QUEUED};
  Ticket ticket{0};
  const char *error{nullptr};  // FAILED: why. A SENT before it means a frame did go out
  uint8_t status{0};           // READ, WRITE: status of the reply (spec 4.3)
  Bytes value;                 // READ: the data of every page
  std::vector<Bytes> replies;  // EXCHANGE: the matching frames
};
// Every accepted request gets QUEUED, then SENT for each frame that went out, then exactly one DONE or FAILED.
// A request refused at submit gets only FAILED. A Stop on a line that echoes ends once its echo came back intact, after
// it was sent once more (STOP_ECHO_MS later), when newer motion to its unit goes out (no resend over it), or on
// reset(), so its DONE may come after a few frames of others.
using Callback = std::function<void(const Result &)>;

// Every frame seen: '<' received, '>' sent by us, '=' our own echo, '!' junk (the bytes the deframer dropped).
using Tap = std::function<void(char dir, const uint8_t *b, size_t n, uint32_t now)>;

struct Counters {
  uint32_t rx{0}, tx{0}, bad{0}, timeouts{0}, busy{0}, echo{0};
  uint32_t stop_resent{0};  // a Stop whose clean echo did not come back on a line that echoes, sent once more
};

class Bus {
 public:
  explicit Bus(Addr me = link::ME);
  ~Bus();
  // Bytes from the wire; breaks arrive as 00.
  void feed(const uint8_t *b, size_t n, uint32_t now);
  // True if a frame may go out now: copy it, put break + frame on the wire, then call sent() once the last byte left.
  bool poll_tx(uint32_t now, Bytes &frame);
  void sent(uint32_t now);
  void tick(uint32_t now);
  // When tick() is due next at the latest.
  uint32_t next_deadline(uint32_t now) const;
  // Link lost or port reopened: every queued and in-flight request fails with BUS_RESET.
  void reset(uint32_t now);
  // The policy must outlive the request. Returns 0 if refused (the callback has already had FAILED).
  Ticket submit(Request r, const Policy &p, Callback cb, uint32_t now);
  void cancel(Ticket t);
  void set_tap(Tap fn) { tap_ = std::move(fn); }
  Counters counters() const { return n_; }
  Addr me() const { return me_; }
  // Stops submitted so far, by any client of this bus: a caller compares it to drop work asked before a Stop.
  // Safe to read from any thread.
  uint32_t stops() const { return stops_; }
  // The latest time the host passed in: what a callback running inside one of the calls above may submit with.
  uint32_t now() const { return now_; }

 private:
  struct Req;
  enum class St : uint8_t { READY, TX, WAIT };  // of cur_: next frame due, frame on the wire, reply awaited
  void step_(uint32_t now);
  void on_frame_(const uint8_t *f, size_t n, uint32_t now);
  void end_cur_(const char *err);
  void finish_(std::unique_ptr<Req> r, const char *err);
  void emit_(const Req &r, Result::Event e, const char *err = nullptr);
  void flush_();
  void page_done_(const link::View &v, uint32_t now);
  void build_(Req &r);
  Req *candidate_() const;
  bool line_free_(uint32_t now) const;

  Addr me_;
  link::Deframer rx_;
  std::deque<std::unique_ptr<Req>> q_;
  std::unique_ptr<Req> cur_;  // owns the bus: a frame on the wire, a reply awaited, or a retry or next page pending
  St st_{St::READY};
  const char *abort_after_tx_{nullptr};  // cur_ fails with this once its frame has left
  uint32_t deadline_{0};
  bool in_tx_{false};  // poll_tx handed out a frame, sent() not called yet
  Bytes tx_frame_;     // that frame
  bool heard_{false}, spoke_{false};
  uint32_t last_rx_{0}, last_tx_end_{0}, now_{0};
  uint32_t last_step_{0};  // when step_ last ran: a longer gap is a host stall, not time the line was busy
  bool stepped_{false};
  // Stops sent, each until its echo comes back intact (single wire: our frames echo, spec 2.4) or it is sent again
  std::vector<std::unique_ptr<Req>> echo_;
  void echo_due_(uint32_t now);
  Ticket next_ticket_{1};
  std::atomic<uint32_t> stops_{0};  // read from other threads (an owner capturing it when it accepts work)
  std::deque<std::pair<Callback, Result>> out_;  // events waiting for flush_
  bool flushing_{false};
  Counters n_;
  Tap tap_;
};

}  // namespace bust4::transport
