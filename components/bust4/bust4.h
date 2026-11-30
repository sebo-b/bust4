// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// BusT4 hub: owns the port, the bus and the roles on one bus task. The main loop talks to it through two queues:
// commands in (actions), events out (triggers, entities, log lines). Nothing on the bus task touches an entity.
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include <bust4/proto/records.h>
#include <bust4/roles/cu.h>
#include <bust4/roles/emulator.h>
#include <bust4/roles/keys.h>
#include <bust4/roles/oxi.h>
#include <bust4/transport/blocking.h>

namespace esphome::bust4 {

// One stored record of the receiver's remote memory (spec 6.3).
struct RemoteSlot {
  int slot{0};
  ::bust4::proto::Remote remote;
  bool disabled() const { return remote.raw[2] & 0x80; }  // top bit of the serial (spec 9.5)
};

// What the control-unit entities show (role tool). Main loop only. Each observation is applied as it comes in.
struct CuView {
  bool available{false};       // the control unit answered; false again once a request to it got no reply
  int state{-1};               // spec 7.1; -1 not known
  int last{-1};                // 04/01 byte 2, last manoeuvre result (spec 8.1, 7.3); -1 not read or not sent
  bool listed{false};          // its command list 04/08 was read
  std::vector<float> position;  // % of 04/11's descriptor range per index (spec 4.4, 4.5); NaN until read or reported
  bool goto_supported{false};   // 04/0F answered 6 bytes (spec 5.2): the cover takes a target position
  bool goto_single{false};      // ... and has one leaf: leaf 2 must be FFFF
};
// What an entity needs read at boot and after a reconnect: 04/08, 04/01, 04/11 (spec 4.5, 8.1), 04/0F (spec 5.2).
enum CuNeed : uint8_t { NEED_COMMANDS = 1, NEED_STATUS = 2, NEED_POSITIONS = 4, NEED_GOTO = 8 };

// A control-unit register shown as an entity (role tool). Which kind of entity fits is checked against the register's
// descriptor (spec 4.5) when it is read.
enum class Fit : uint8_t { NUMBER, SELECT, SWITCH, SENSOR };
struct Tuned {
  uint8_t dev{4}, reg{0};
  int index{-1};  // -1: a register without indexes (spec 4.4)
  Fit fit{Fit::SENSOR};
  ::bust4::roles::Param param;  // the last read (main loop); param.desc.ok false before the first
  uint32_t gen{0};  // the connection param was read in: from another one, the entity shows nothing and takes no write
  const char *unfit{"not read yet"};  // why the entity shows nothing; nullptr once it shows the register
  const char *ro{nullptr};  // why a writable entity takes no write while it shows the register (the menu, spec 4.6)
  std::function<void(const Tuned &, bool available)> fn;
  bool writable() const { return fit != Fit::SENSOR; }
  // The value at the entity's index, if one of the descriptor's size was read.
  bool raw(uint32_t &v) const;
  // A raw value as shown: scaled as the descriptor says (spec 4.5), signed for unit 05.
  float shown(uint32_t raw) const;
};

#ifdef USE_ESP32
// Drives tx to the bus's idle level before setup (codegen, a static initializer): see bust4.cpp.
bool release_tx_at_boot(int tx, bool open_drain);
#endif

// RECEIVER: the receiver alone; WITH_CONTROL_UNIT, SWING, SLIDING, BARRIER: and a control unit (the first is a swing).
enum class Simulator : uint8_t { OFF, RECEIVER, WITH_CONTROL_UNIT, SWING, SLIDING, BARRIER };

template<typename... Ts> class SlotAction;

// Another user of the hub's bus (the Gate Console), on the bus task: every frame the bus taps, and once per step before
// the bus picks its next frame, where it may submit to the bus (a Stop submitted there goes first).
class BusUser {
 public:
  virtual ~BusUser() = default;
  virtual void bus_tap(char dir, const uint8_t *f, size_t n, uint32_t now) = 0;
  virtual void bus_step(uint32_t now) = 0;
  // Its own receiver client has an operation running or waiting: the hub starts none of its own then.
  virtual bool bus_receiver_busy() const { return false; }
  // Its own control-unit client has an operation running or waiting: the hub holds its reads and refuses its writes.
  virtual bool bus_cu_busy() const { return false; }
};

class Bust4 : public Component {
 public:
  // Codegen, before any setup.
  void set_bus_user(BusUser *u) { user_ = u; }
  // Bus task only (a BusUser's calls): the bus, the role, whether frames may go out now (control_unit: the emulator
  // runs and heard no control unit), the control unit found (role tool), the receiver's address.
  ::bust4::transport::Bus &bus() { return *bus_; }
  bool control_unit_role() const { return control_unit_; }
  bool may_transmit() const { return oxi_ && may_tx_(); }
  bool control_unit_address(::bust4::link::Addr &a) const {
    if (cu_found_) a = cu_addr_;
    return cu_found_;
  }
  ::bust4::link::Addr receiver_address() const { return {uint8_t(rx_addr_ >> 8), uint8_t(rx_addr_)}; }
  // Bus task. The hub's receiver client has an operation running or waiting, or a receiver command waits for the bus
  // task: a BusUser starts none of its own then.
  bool receiver_busy() const { return oxi_ && (!oxi_->idle() || rx_queued_ > 0); }
  // Bus task. A record's function as the remotes select names it, "" without one.
  std::string remote_function(const ::bust4::proto::Remote &r) const { return function_of_ ? function_of_(r) : ""; }
  // Bus task. A BusUser read the remote list to its end, or the configuration word: the entities show it as if the hub
  // had read it.
  void remotes_read(std::vector<RemoteSlot> rows);
  void receiver_word(uint16_t word);
  // Bus task. A BusUser wrote to the remote memory: the list is read again where an entity shows it.
  void receiver_changed();
  // Bus task. A BusUser erased the receiver's keys or everything (spec 6.12): the word is read again where an entity
  // shows it.
  void receiver_settings_changed();
  // Bus task. The hub's control-unit client has an operation running or waiting (discovery, boot or reconnect reads, a
  // register read or write), or one waits for the bus task: a BusUser starts none of its own then.
  bool cu_busy() const { return cu_ && (!cu_->idle() || cu_busy_ || cu_queued_ > 0); }
  // Bus task. The connection count: bumped when the control unit was lost and when a boot or reconnect read starts.
  uint32_t cu_generation() const { return gen_; }
  // Bus task. A BusUser read or wrote the hub's control unit: the entities of the same registers show it, as if the
  // hub had read it. value empty: not known now.
  void cu_seen_status(::bust4::link::Addr from, const ::bust4::roles::Status &s);
  void cu_seen_value(::bust4::link::Addr from, uint8_t dev, uint8_t reg, int index, const ::bust4::link::Bytes &value);
  void cu_seen_position(::bust4::link::Addr from, const ::bust4::proto::Desc &d, size_t index,
                        const ::bust4::roles::Position &p);

  void set_pins(int tx, int rx) {
    tx_pin_ = tx;
    rx_pin_ = rx;
  }
  void set_uart_num(int n) { uart_num_ = n; }
  void set_control_unit(bool cu) { control_unit_ = cu; }
  void set_automation_type(uint8_t t) { type_ = t; }
  void set_receiver_address(uint16_t a) { rx_addr_ = a; }
  void set_simulator(Simulator s) { sim_ = s; }
  // Role tool: the control unit's address; without it, discovery finds it (spec 4.5).
  void set_control_unit_address(uint16_t a) {
    cu_addr_ = {uint8_t(a >> 8), uint8_t(a)};
    cu_found_ = true;
    cu_shown_ = a;
  }
  // Codegen, role tool: an entity sends this run command (spec 3.1); its policy allows exactly these.
  void allow_command(uint8_t cmd) {
    cu_cmds_.push_back(cmd);
    cu_wanted_ = true;
    cu_needs_ |= NEED_COMMANDS;
  }
  // Codegen, role tool: a register as an entity. A writable one adds the register to the policy's SETs and needs the
  // command list read (writes wait for it).
  Tuned *add_param(uint8_t dev, uint8_t reg, int index, Fit fit, std::function<void(const Tuned &, bool)> fn) {
    tuned_.push_back(Tuned{dev, reg, index, fit, {}, 0, "not read yet", nullptr, std::move(fn)});
    cu_wanted_ = true;
    if (fit != Fit::SENSOR) cu_needs_ |= NEED_COMMANDS;
    return &tuned_.back();
  }
  void add_cu_listener(std::function<void(const CuView &)> fn, uint8_t needs) {
    cu_listeners_.push_back(std::move(fn));
    cu_wanted_ = true;
    cu_needs_ |= needs;
    if (needs & NEED_GOTO) goto_wanted_ = true;
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override;  // stops the bus task: nothing is sent after it
  float get_setup_priority() const override { return setup_priority::DATA; }

  // Main loop only. A list read waits until the bus may transmit (control_unit: the emulator runs). Receiver writes
  // (learn, remove, enable) are refused with a message instead: before then, and while another one runs.
  void read_remotes();
  void learn(int32_t command, uint32_t duration_ms);  // command 0: Mode I, the whole remote; 1-15 Mode II
  void learn_stop();
  // serial: the remote meant (a select's row); the write happens only if the slot still holds it. -1: a slot number.
  void remove_remote(int slot, const std::string &label = "", int32_t serial = -1);
  // enabled: 1 or 0, or -1 to toggle what the receiver holds (a fresh read).
  void set_remote_enabled(int slot, int enabled, const std::string &label = "", int32_t serial = -1);
  void set_state(uint8_t state);
  // A bit of the receiver's configuration word (spec 6.6), on = enabled (the bit cleared): read, change, write, read
  // back; the listeners get the word read back. Refused like the other receiver writes, before the word was read, and
  // for a bit no switch owns.
  void set_config_bit(int bit, bool on);
  // A run command to the control unit (spec 3.1), then 04/01 read back (spec 9.2). 02 is the exact Stop: one pending
  // Stop at a time, sent before the bus's next frame; it drops motion commands still waiting here.
  void command(uint8_t cmd);
  // Main loop. One SET of 04/0F (spec 5.2), the cover's target position: leaf 1 0-1000, leaf 2 0-1000 or FFFF (FFFF on
  // a one-leaf unit). Sent only once the unit's GET said it has 04/0F; a Stop drops it before it goes out. Untested on
  // hardware: no unit with this register was available.
  void go_to(uint32_t leaf1, uint32_t leaf2);
  const CuView &cu_view() const { return view_; }
  // Main loop. One SET of the entity's register, validated against its descriptor, then read back (spec 4.3, 4.4);
  // the entity gets the value read back, none if the SET went out and nothing was read back, else the one it had.
  // Refused with a message while the control unit is gone, before the command list was read, before the register was
  // read again in this connection, while another write runs (receiver writes included), for an entity that does not
  // show its register, and for a register the menu does not offer for editing (spec 4.6).
  void write_param(Tuned *t, uint32_t raw);
  // Main loop: the entity shows what it holds again, unavailable while the unit is gone or not read since it came back.
  void show_param(Tuned *t) { t->fn(*t, shows_(*t)); }
  // Every register entity's descriptor and value again (user-started).
  void read_parameters();
  void simulate_key(uint8_t value, bool mode2, uint32_t hold_ms);
  void simulate_remote(uint32_t serial);
  // false: the control unit falls silent. after_status: it answers the next 04/01, then falls silent.
  void simulate_control_unit(bool present = true, bool after_status = false);
  bool learning() const { return learning_; }
  bool refused() const { return refused_; }
  // Simulator only: the last state event the simulated receiver heard (spec 3.4), -1 before the first; learn-mode arms
  // and slot SETs it got; ms from the emulator's start to the first frame from 00 03 it heard, -1 before that.
  int simulated_state() const { return sim_state_; }
  int simulated_arms() const { return sim_arms_; }
  int simulated_slot_sets() const { return sim_slot_sets_; }
  int simulated_first_cu_ms() const { return sim_first_cu_ms_; }
  int simulated_tx() const { return sim_tx_; }  // frames this hub put on the simulated wire
  int simulated_config_reads() const { return sim_cfg_gets_; }  // GETs and SETs of 0A/40 the simulated receiver got
  int simulated_config_writes() const { return sim_cfg_sets_; }
  int simulated_cu_writes() const { return sim_cu_sets_; }  // SETs the simulated control unit got
  // The simulated receiver refuses SETs of 0A/40 (or not), still takes the word when apply_refused, and leaves GETs of
  // 0A/40 unanswered for silent_ms from now. set_budget >= 0: it takes that many more SETs of any register, then
  // refuses them all (status F2, spec 4.3); -1: no limit.
  void simulate_receiver(bool refuse_config_writes, bool apply_refused, uint32_t silent_ms, int set_budget = -1);
  // The simulated control unit's INFO 04/61 gives another list (or its own again).
  void simulate_relist(bool on);
  // A SET of this register past every entity check, with the descriptor an entity read: the policy decides alone.
  void simulate_param_write(uint8_t reg, uint32_t value);

  // Triggers and the select's hooks, set up by codegen.
  void add_on_key(Trigger<std::string, bool, uint8_t, uint32_t> *t) { key_t_.push_back(t); }
  void add_on_remotes(Trigger<std::vector<RemoteSlot>> *t) { remotes_t_.push_back(t); }
  void add_on_learned(Trigger<std::vector<uint8_t>, int> *t) { learned_t_.push_back(t); }
  void add_on_message(Trigger<std::string> *t) { message_t_.push_back(t); }
  void add_on_refused(Trigger<> *t) { refused_t_.push_back(t); }
  void add_remotes_listener(std::function<void(const std::vector<RemoteSlot> &)> fn) { listeners_.push_back(std::move(fn)); }
  // Names for messages: a row's label, a record's function. The remotes select provides them.
  void set_namer(std::function<std::string(int)> label, std::function<std::string(const ::bust4::proto::Remote &)> fn) {
    label_of_ = std::move(label);
    function_of_ = std::move(fn);
  }
  void set_read_at_boot() { read_at_boot_ = true; }
  // Receiver entities: each key action (spec 3.6); the configuration word (spec 6.6), read at boot and after the
  // receiver failed to answer. A switch owns its bit: set_config_bit writes only owned bits.
  void add_key_listener(std::function<void(const ::bust4::roles::KeyAction &)> fn) { key_listeners_.push_back(std::move(fn)); }
  void add_config_listener(uint8_t bit, std::function<void(uint16_t)> fn) {
    cfg_bits_ |= 1u << bit;
    cfg_listeners_.push_back(std::move(fn));
  }

 protected:
  template<typename... Ts> friend class SlotAction;
  // The receiver client's policy, closed for good once a control unit was seen: checked again when a frame is handed
  // out, so it also stops a request already queued in the step that saw the refusal.
  class Barrier : public ::bust4::transport::Policy {
   public:
    // learn: the hub's learn generation and the one its learned record's store was started in (writes only)
    Barrier(const Policy &inner, const bool &shut, const Bust4 *learn = nullptr) : inner_(inner), shut_(shut), learn_(learn) {}
    const char *check(const uint8_t *f, size_t n) const override;

   private:
    const Policy &inner_;
    const bool &shut_;
    const Bust4 *learn_;
  };
  // The control-unit client's policy: a SET leaves only in the connection it was asked in, checked when its frame is
  // handed out; everything else as the inner policy says.
  class WriteGate : public ::bust4::transport::Policy {
   public:
    WriteGate(const Policy &inner, const Bust4 &hub) : inner_(inner), hub_(hub) {}
    const char *check(const uint8_t *f, size_t n) const override;

   private:
    const Policy &inner_;
    const Bust4 &hub_;
  };
  using Cmd = std::function<void(uint32_t now)>;
  struct Queued {
    Cmd fn;
    bool tx;  // transmits: waits until the bus may transmit
    const char *what;
    bool motion{false};  // a run command other than Stop: a Stop drops it
    bool rx{false};      // uses the receiver: waits while the BusUser's receiver client is busy
    bool cu{false};      // a register read or write: waits while the BusUser's control-unit client is busy
    bool go_to{false};   // the cover's 04/0F SET: refused, not queued, while the BusUser's control-unit client runs
  };
  void start_();
  void run_();
  void step_();
  bool room_(const char *what, bool bounded);
  bool post_(Cmd fn, bool tx, const char *what, bool bounded = true, bool rx = false, bool cu = false,
             bool motion = false, bool go_to = false);
  bool may_write_(const char *what, bool learn);
  bool slot_ok_(const char *what, int slot);
  void edit_done_();
  void emit_(std::function<void()> fn);
  void message_(std::string text);
  void tap_(char dir, const uint8_t *f, size_t n, uint32_t now);
  void key_(const ::bust4::roles::KeyAction &a);
  void read_list_(uint32_t now);
  void read_from_(int n, int empties, std::shared_ptr<std::vector<RemoteSlot>> rows);
  struct LearnSession;
  void learn_(uint8_t cmd, uint32_t duration_ms, uint32_t gen, uint32_t now);
  void learn_cancel_();
  void learn_over_(const std::shared_ptr<LearnSession> &s);
  std::string label_(int slot, const std::string &label) const;
  std::string function_(const ::bust4::proto::Remote &r) const;
  bool may_tx_() const;
  void cfg_read_(uint32_t now);  // bus task
  void rx_failed_(const char *error);  // bus task: a receiver operation failed with this error
  void cfg_publish_();           // main loop
  // Control unit (role tool), bus task.
  void cu_start_(uint32_t now);
  void cu_discover_(uint32_t now);
  void cu_read_(uint32_t now);
  void cu_command_(uint8_t cmd, uint32_t now);
  void heard_event_(::bust4::link::Addr from);
  void cu_status_(const ::bust4::roles::Status &s);
  void cu_positions_(std::function<void()> then);
  void pos_seen_(const ::bust4::proto::Desc &d, size_t i, const ::bust4::roles::Position &p);
  void cu_watch_(uint8_t state);
  void cu_failed_(const char *what, const char *error);
  void cu_params_(size_t i, std::function<void()> then);
  void cu_goto_(std::function<void()> then);
  void cu_bump_();
  void cu_menu_(std::function<void()> then);
  const char *menu_why_(::bust4::roles::Param &p) const;
  bool wanted_(const ::bust4::roles::Param &p, int index) const;
  void cu_publish_();  // main loop
  bool shows_(const Tuned &t) const { return view_.available && t.gen == gen_; }  // main loop
  void param_read_(Tuned &t);  // main loop
  void param_write_(Tuned *t, const ::bust4::roles::Param &p, uint32_t raw, const std::string &what, uint32_t gen,
                    uint32_t now);
  static float percent_(const ::bust4::proto::Desc &d, uint32_t raw);

  int tx_pin_{-1}, rx_pin_{-1}, uart_num_{1};
  bool control_unit_{false};
  uint8_t type_{0x03};
  uint16_t rx_addr_{0x000A};
  Simulator sim_{Simulator::OFF};
  bool read_at_boot_{false};
  bool started_{false};

  // Main loop state
  bool learning_{false};
  int learns_{0};         // learn sessions not over yet, their store included
  bool editing_{false};   // a remove or enable change runs
  bool read_deferred_{false};
  bool failed_logged_{false};
  std::atomic<uint32_t> learn_gen_{0};  // bumped by learn() and learn_stop(): a learn command with an older one is void
  uint32_t store_gen_{0};  // bus task: the learn generation the learned record's store belongs to (Barrier)
  std::atomic<bool> ready_{false};      // the bus may transmit
  std::atomic<bool> refused_{false};
  std::atomic<bool> stop_{false};
  std::atomic<bool> user_rx_{false};  // the BusUser's receiver client is busy (bus task writes)
  std::atomic<int> rx_queued_{0};     // receiver commands posted, not yet run or dropped
  std::atomic<bool> user_cu_{false};  // the BusUser's control-unit client is busy (bus task writes)
  std::atomic<int> cu_queued_{0};     // register reads and writes posted, not yet run
  std::atomic<uint32_t> goto_op_{0};      // the client's go_to operation, for replacing a pending one
  std::atomic<uint32_t> goto_cancel_{0};  // a go_to operation to cancel on the bus task
  std::atomic<int> sim_state_{-1}, sim_arms_{0}, sim_slot_sets_{0}, sim_first_cu_ms_{-1}, sim_tx_{0}, sim_cfg_gets_{0},
      sim_cfg_sets_{0}, sim_cu_sets_{0};
  int cfg_word_{-1};  // the configuration word last read, -1 before
  CuView view_;
  int cu_shown_{-1};  // the control unit's address, for dump_config; -1 before discovery found it
  std::atomic<bool> stop_pending_{false};
  std::atomic<uint32_t> stop_asked_{0};  // every hub Stop asked, coalesced ones too
  uint32_t own_stops_{0};                // our Stops the bus counted (already in stop_asked_), under stop_mu_
  std::mutex stop_mu_;                   // our Stop's submit, against stops_now_()
  uint32_t stops_now_();
  void flush_stop_(uint32_t now);
  std::atomic<int> cu_inflight_{0};  // commands posted, not yet sent and read back
  std::vector<std::function<void(const CuView &)>> cu_listeners_;
  int last_state_{-1};
  std::deque<Tuned> tuned_;  // codegen adds them; stable addresses
  bool writing_{false};      // a register write runs
  bool shown_available_{false};
  uint32_t shown_gen_{0};
  // The connection: bumped when the control unit is marked gone and when a boot or reconnect read starts (bus task).
  std::atomic<uint32_t> gen_{0};
  std::thread thread_;
  std::vector<Trigger<std::string, bool, uint8_t, uint32_t> *> key_t_;
  std::vector<Trigger<std::vector<RemoteSlot>> *> remotes_t_;
  std::vector<Trigger<std::vector<uint8_t>, int> *> learned_t_;
  std::vector<Trigger<std::string> *> message_t_;
  std::vector<Trigger<> *> refused_t_;
  std::vector<std::function<void(const std::vector<RemoteSlot> &)>> listeners_;
  std::vector<std::function<void(const ::bust4::roles::KeyAction &)>> key_listeners_;
  std::vector<std::function<void(uint16_t)>> cfg_listeners_;
  uint16_t cfg_bits_{0};  // the bits switches own
  std::function<std::string(int)> label_of_;
  std::function<std::string(const ::bust4::proto::Remote &)> function_of_;

  // Between the two
  std::mutex mu_;
  std::deque<Queued> cmds_;
  std::deque<std::function<void()>> events_;
  // The newest movement event while nothing was queued after it: a later one replaces it (latest wins).
  struct Move {
    uint8_t state;
    float pct;
    bool pos;  // pct is the position of a 04/11 without indexes
  };
  std::shared_ptr<Move> move_;
  uint32_t emitted_{0}, move_at_{0};

  // Bus task only
  std::unique_ptr<::bust4::transport::Port> port_;
  std::unique_ptr<::bust4::transport::Bus> bus_;
  std::unique_ptr<::bust4::transport::Blocking> io_;
  std::unique_ptr<::bust4::transport::AllowList> policy_;
  std::unique_ptr<Barrier> barrier_, read_barrier_;  // the receiver client's writes and reads
  std::unique_ptr<::bust4::roles::OxiClient> oxi_;
  std::unique_ptr<::bust4::roles::Emulator> emu_;
  ::bust4::roles::KeyTracker keys_{1600, 3000};
  struct LearnSession {
    ::bust4::roles::OpId id{::bust4::roles::OpId::NONE}, store{::bust4::roles::OpId::NONE};
    uint32_t gen{0};
    bool got{false}, cancelled{false}, learn_done{false}, storing{false};
    ::bust4::link::Bytes rec;  // the first report's record, stored once learn mode is confirmed off; empty: none fits
    uint8_t key{0};
    std::string text;
  };
  std::shared_ptr<LearnSession> session_;
  bool reading_{false}, reread_{false};
  bool refused_seen_{false};
  bool cfg_retry_{false}, rx_heard_{false};  // the word to read again; a frame from the receiver came in
  uint32_t cfg_at_{0};                       // when the word was last read
  int cfg_quick_{0};                         // retries since the last word read that went through
  int keys_dropped_{0};                      // key actions dropped while the main loop fell behind
  std::unique_ptr<::bust4::transport::AllowList> cu_policy_;
  std::unique_ptr<WriteGate> cu_gate_;
  std::unique_ptr<::bust4::roles::CuClient> cu_;
  uint32_t write_gen_{0};    // the connection the running write was asked in
  bool menu_wanted_{false};  // a writable register entity: the menu says which registers take writes (spec 4.6)
  bool menu_read_{false};    // menu_ was read in this connection
  ::bust4::link::Bytes menu_;
  std::vector<uint8_t> cu_cmds_;
  bool cu_wanted_{false};
  bool goto_wanted_{false};  // a cover takes a target position: 04/0F is read and its SET allowed
  uint8_t cu_needs_{0};  // CuNeed bits
  ::bust4::link::Addr cu_addr_{};
  bool cu_found_{false};   // cu_addr_ is the control unit
  // Before discovery: the sender of state or movement events (spec 3.4, 3.5); heard_n_ 2 means more than one sender.
  ::bust4::link::Addr heard_cu_{};
  int heard_n_{0};
  bool cu_busy_{false};    // discovery, boot or reconnect read running
  bool cu_ident_{false};   // its command list (04/08) was read
  std::vector<::bust4::transport::AllowList::Reg> param_regs_;  // each register entities show, once
  bool cu_gone_{false};    // a request to it got no reply
  bool cu_retry_{false};   // a read failed: the next frame from it reads again
  bool cu_back_{false};    // a frame from it came in while gone or after a failed read
  uint32_t cu_started_{0};  // when the last boot/reconnect read started
  int cu_quick_{0};         // retries after a failed read since the last read that went through
  bool cu_search_{false};  // discovery found none: again on the next control unit event (sender 04)
  bool cu_heard_{false};
  std::vector<::bust4::transport::Ticket> cu_sent_;  // motion commands not sent yet
  ::bust4::proto::Desc pos_desc_;  // 04/11 (spec 4.5)
  bool pos_read_{false};     // pos_desc_ was read
  bool pos_indexed_{false};  // 04/11 has indexes: a movement event (no index, spec 3.5) is not a leaf's position
  uint8_t watch_{0};         // after our command: 1 sent, 2 the manoeuvre runs; its end reads an indexed 04/11 once
  bool goto_logged_{false};  // the position-support hint was logged once
  uint32_t t0_{0};  // the bus task's start
  BusUser *user_{nullptr};
};

}  // namespace esphome::bust4
