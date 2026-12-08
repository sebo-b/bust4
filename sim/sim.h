// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// A simulated control unit and radio receiver on one bus, for tests, and on request a power supply and a second
// receiver that answer only plain register access (spec 4.2-4.6). Host-portable: no threads, no clock; the caller
// passes the time. It shares this library's reading of the spec, so passing here proves the code agrees with that
// reading, not that real hardware does.
#include <deque>
#include <map>
#include <vector>
#include "bust4/link/frame.h"

namespace bust4::sim {

using link::Addr;
using link::Bytes;

struct Reg {
  uint8_t dev, reg;
  bool can_get, can_set, indexed;
  Bytes info;    // INFO reply data (spec 4.5). Empty: the register has no descriptor
  Bytes val0, val1;  // value; val1 is index 1 of an indexed register
};

// One made-up product. Values are plausible, not anyone's installation.
struct Fixture {
  const char *name;
  std::vector<Reg> regs;
  Bytes menu;          // 00/10 (spec 4.6), or 00/0F on a receiver (spec 6.1)
  uint8_t mode2[16];   // this unit's Mode II list (spec 6.7): receiver command number -> run command
  // 04/0F (spec 5.2): this unit has it (a GET answers 6 bytes) and has two leaves (bytes 4-5 are not FFFF)
  bool has_goto{false}, two_leaves{false};
};
const Fixture &swing();    // two leaves: per-leaf arrays, pulses, % slow-downs, list registers
const Fixture &sliding();  // one motor, virtual positions with a 04/10 ratio
const Fixture &barrier();  // 1-byte position in degrees
const Fixture &swing_ho7124();  // the swing unit with the identity strings spec 5.1 recognises as HO7124
const Fixture &receiver();  // device 00 and the plain device 0A registers of the receiver
const Fixture &power_supply();  // device 11 (spec 5.3) with a 00/10 menu: plain register access only
const Fixture &receiver2();     // a second receiver with a 00/10 menu: plain register access only

constexpr Addr CU{0x00, 0x03}, RX{0x00, 0x0A}, PSU{0x00, 0x11}, RX2{0x00, 0x0B};
constexpr size_t SLOTS = 1024, REC = 8;

class Sim {
 public:
  explicit Sim(const Fixture &cu = swing(), const Fixture &rx = receiver());
  // Bytes on the wire (breaks as 00) from anyone but the simulator.
  void feed(const uint8_t *b, size_t n, uint32_t now);
  void tick(uint32_t now);
  // Next frame due, without its break.
  bool poll(uint32_t now, Bytes &out);
  // A key on a stored remote: the receiver's key frames and the control unit's reaction (spec 3.6). value is the Mode I
  // mask or, with mode2, the Mode II command. Held for hold_ms: the frame repeats about every 1.05 s, then the release.
  void press_key(uint8_t value, uint32_t now, bool mode2 = false, uint32_t hold_ms = 400);

  Bytes value(uint8_t dev, uint8_t reg, int idx = 0) const;
  Bytes value_at(Addr node, uint8_t dev, uint8_t reg, int idx = 0) const;  // PSU or RX2
  const uint8_t *slot(size_t n) const { return &slots_[n * REC]; }
  size_t slots_used() const;
  uint8_t state() const { return state_; }
  bool learning() const { return learn_until_ != 0; }

  uint32_t reply_min{5}, reply_max{50};  // ms, the control unit's randomised backoff (spec 2.4)
  bool inject_truncated{true};           // every 40th frame: a truncated copy, then the good frame
  int bootloader_hits{0}, delete_hits{0};
  uint32_t erase_ms{3000};  // 0A/20: how long an erase takes, in the background (spec 6.12)
  uint8_t selftest_result{2};  // 04/DE after a self-test (spec 5.2): 2 passed, 3 failed
  int selftest_starts{0};      // SETs of 04/DE the control unit got
  // MC800 CHA00b (spec 4.2, 4.5, 5.2): this 04 register's GET answers with end one too high (0: none); INFO 04/DE
  // answers F2 and its GET 2 bytes
  uint8_t end_plus_one{0};
  bool mc800_selftest{false};
  uint32_t frames_out{0}, truncated{0};
  // An unstored remote that presses its key while learn mode runs (spec 6.4). 0: nobody presses.
  uint32_t learn_serial{0x0A0B0C};
  bool cu_present{true};   // false: the receiver is alone on the bus
  bool psu_present{false}, rx2_present{false};  // the power supply at PSU, the second receiver at RX2
  int extra_sets{0};                            // SETs the power supply and the second receiver got
  bool rx_search{false};   // the receiver starts unbound and searches for a control unit (spec 6.10)
  int rx_heard_state{-1};  // the last state event the receiver heard
  int rx_arms{0}, rx_slot_sets{0};  // learn-mode arms (SET 0A/26, non-zero) and SETs of 0A/25 the receiver got
  int rx_config_gets{0}, rx_config_sets{0};  // GETs and SETs of 0A/40 the receiver got
  int cu_sets{0};                            // SETs the control unit got, any register
  bool refuse_config_sets{false};           // the receiver refuses a SET of 0A/40 (status F2, spec 4.3)
  bool apply_refused_config_sets{false};    // ... and still takes the new word (spec 4.3)
  bool goto_unlearned{false};               // 04/0F: SET answers 00 and nothing moves (spec 5.2, no learned positions)
  bool goto_refused{false};                 // 04/0F: SET refused (F2), and the gate moves all the same (spec 4.3)
  uint32_t config_silent_until{0};          // GETs of 0A/40 go unanswered before this time
  bool rx_silent{false};                    // the receiver answers nothing
  bool rx_refuse_sets{false};               // the receiver refuses every SET (status F2, spec 4.3)
  int rx_set_budget{-1};                    // >= 0: the receiver takes this many more SETs, then refuses them all
  int rx_drop_slot{-1};
  bool rx_ack_unapplied{false};             // the receiver acknowledges every SET (status 00) and keeps nothing                     // reads of this slot of remote memory go unanswered
  bool heard_cu{false};             // a frame from 00 03 came in from outside the simulator, first at heard_cu_at
  uint32_t heard_cu_at{0};
  // Discovery on a crowded bus: the receiver answers WHO first, then a reply from a wildcard source (spec 2.3, not a
  // node), the control unit, and a second type-04 node at 00 05 that answers nothing else.
  bool crowded{false};
  int refuse_commands{0};       // this many INFO 04/08 requests are refused (status FD) before the list is given
  bool vanish_after_status{false};  // the control unit answers the next 04/01, then falls silent
  bool relist{false};  // INFO 04/61 gives another list than the fixture's, as a unit whose descriptor changed
  // A control unit joins the bus: it answers from now on and reports its state once (spec 3.4). One that fell silent
  // while moving has stopped (state 1).
  void cu_appears(uint32_t now);
  bool rx_bound() const { return rx_bound_; }

 private:
  struct Out {
    uint32_t due;
    Bytes raw;
  };
  void on_frame_(const link::View &v, uint32_t now);
  void cu_dmp_(const link::View &v, uint32_t now);
  void rx_dmp_(const link::View &v, uint32_t now);
  void cu_dep_(const link::View &v, uint32_t now);
  void extra_dmp_(const Fixture &fx, Addr self, const link::View &v, uint32_t now);
  int node_(const Fixture &fx) const;
  bool plain_(const Fixture &fx, Addr self, const link::View &q, uint32_t now);
  void page_(Addr self, const link::View &q, const Bytes &v, uint32_t now);
  void reply_(Addr self, const link::View &q, uint8_t run, uint8_t end, uint8_t status, const Bytes &data, uint32_t now);
  void queue_(const Bytes &f, uint32_t now);
  void event_(uint32_t now, Addr to, const Bytes &msg);
  void start_move_(uint8_t st, uint8_t target, uint32_t now);
  void start_move_to_(int pos, uint32_t now);  // 04/0F: to a position in 04/11's counts
  void set_pos_(int pos);
  uint32_t delay_();

  const Fixture &cu_, &rx_fx_;
  link::Deframer rx_;
  std::deque<Out> out_;
  std::map<uint32_t, Bytes> vals_;  // device 00 kept apart per node: CU and receiver
  uint8_t state_{5}, target_{5}, last_{0};
  uint32_t move_start_{0}, move_end_{0}, next_ev_{0};
  bool moving_{false};
  int pos_from_{0}, pos_to_{0}, pos_{0}, open_pos_{0};
  uint32_t rnd_{12345}, replies_{0};
  std::vector<uint8_t> slots_;
  Addr learner_{};
  uint32_t learn_until_{0}, learn_next_{0};
  int learn_sent_{0};
  uint32_t erase_at_{0};  // when the erase asked of 0A/20 is done
  bool selftest_wait_{false};  // a self-test asked, held back while moving (spec 5.2)
  uint32_t selftest_end_{0};
  uint32_t search_end_{0};
  uint8_t search_done_{0};
  bool rx_bound_{false};
  Bytes key_;  // the held key's frame, empty when no key is held
  uint32_t key_next_{0}, key_end_{0};
  uint32_t rx_search_next_{0};
  void bind_(uint32_t now);
};

}  // namespace bust4::sim
