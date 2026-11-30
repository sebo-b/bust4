// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4.h"
#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <thread>
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <bust4/proto/dep.h>
#include <bust4/proto/desc.h>
#include <bust4/proto/dmp.h>
#include <bust4/proto/names.h>
#include <bust4/roles/emulator.h>
#include <bust4/transport/blocking.h>
#ifdef USE_ESP32
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_pthread.h"
#include "esp_rom_gpio.h"
#if __has_include("hal/uart_periph.h")  // ESP-IDF 6 moved it and renamed the pin indexes
#include "hal/uart_periph.h"
#define BUST4_UART_TX SOC_UART_PERIPH_SIGNAL_TX
#define BUST4_UART_RX SOC_UART_PERIPH_SIGNAL_RX
#else
#include "soc/uart_periph.h"
#define BUST4_UART_TX SOC_UART_TX_PIN_IDX
#define BUST4_UART_RX SOC_UART_RX_PIN_IDX
#endif
#endif
#ifdef USE_BUST4_SIM
#include "sim.h"
#endif

namespace esphome::bust4 {

namespace b4 = ::bust4;
using b4::link::Bytes;
using b4::roles::KeyAction;
using b4::transport::Result;

static const char *const TAG = "bust4";
static constexpr uint32_t RETRY_MS = 60000;  // least time between boot-read retries after a failed read
// Least time between discoveries when none answered: a unit whose WHO answer never counts (a collision, a wildcard
// source) would otherwise get a WHO after each of its events, during a manoeuvre after every movement event.
static constexpr uint32_t DISCOVER_MS = 60000;
static constexpr size_t MAX_CMDS = 16;  // commands waiting for the bus task
static constexpr size_t MAX_EVENTS = 64;  // events waiting for the main loop, past which key actions are dropped
static constexpr int MAX_INFLIGHT = 4;  // control-unit commands between the main loop and their read-back

namespace {

#ifdef USE_ESP32
// 19200 8N1 (spec 1.1); the break is a 00 at 9600 baud (spec 2.1). Single wire (spec 1.1): one open-drain pad
// carries both UART signals.
class UartPort : public b4::transport::Port {
 public:
  explicit UartPort(const std::atomic<bool> &stop) : stop_(stop) {}
  bool begin(int uart, int tx, int rx) {
    port_ = uart_port_t(uart);
    uart_config_t c{};
    c.baud_rate = 19200;
    c.data_bits = UART_DATA_8_BITS;
    c.parity = UART_PARITY_DISABLE;
    c.stop_bits = UART_STOP_BITS_1;
    c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    c.source_clk = UART_SCLK_DEFAULT;
    esp_err_t e = uart_driver_install(port_, 1024, 0, 0, nullptr, 0);
    if (e == ESP_OK) e = uart_param_config(port_, &c);
    // Each byte reaches the ring as it arrives, not at 120 bytes or 10 idle characters: the quiet check sees a frame.
    if (e == ESP_OK) e = uart_set_rx_full_threshold(port_, 1);
    if (e == ESP_OK) e = uart_set_rx_timeout(port_, 1);
    if (e == ESP_OK && tx != rx) {
      e = uart_set_pin(port_, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
      if (e == ESP_OK) e = gpio_set_pull_mode(gpio_num_t(rx), GPIO_PULLUP_ONLY);
    } else if (e == ESP_OK) {
      const auto g = gpio_num_t(tx);
      gpio_reset_pin(g);
      e = gpio_set_direction(g, GPIO_MODE_INPUT_OUTPUT_OD);  // pulls low only; reads the line
      if (e == ESP_OK) e = gpio_set_pull_mode(g, GPIO_PULLUP_ONLY);
      esp_rom_gpio_connect_out_signal(tx, UART_PERIPH_SIGNAL(uart, BUST4_UART_TX), false, false);
      esp_rom_gpio_connect_in_signal(tx, UART_PERIPH_SIGNAL(uart, BUST4_UART_RX), false);
    }
    return e == ESP_OK;
  }
  int read(uint8_t *b, size_t max, uint32_t wait_ms) override {
    size_t avail = 0;
    uart_get_buffered_data_len(port_, &avail);
    if (!avail) {  // wait for the first byte only, then take what is there
      if (uart_read_bytes(port_, b, 1, std::max<TickType_t>(1, pdMS_TO_TICKS(wait_ms))) <= 0) return 0;
      uart_get_buffered_data_len(port_, &avail);
      const int n = avail ? uart_read_bytes(port_, b + 1, std::min(avail, max - 1), 0) : 0;
      return 1 + std::max(n, 0);
    }
    const int n = uart_read_bytes(port_, b, std::min(avail, max), 0);
    return std::max(n, 0);
  }
  void write(const uint8_t *f, size_t n) override {
    if (stop_) return;
    const uint8_t zero = 0;
    uart_wait_tx_done(port_, pdMS_TO_TICKS(50));
    uart_set_baudrate(port_, 9600);
    uart_write_bytes(port_, &zero, 1);
    uart_wait_tx_done(port_, pdMS_TO_TICKS(50));
    uart_set_baudrate(port_, 19200);
    uart_write_bytes(port_, f, n);
    uart_wait_tx_done(port_, pdMS_TO_TICKS(50));
  }
  uint32_t now() override { return millis(); }

 private:
  const std::atomic<bool> &stop_;
  uart_port_t port_{UART_NUM_1};
};
#endif

#ifdef USE_BUST4_SIM
// The library simulator as the wire: its frames come in with a break, ours go out to it and come back as echo.
class SimPort : public b4::transport::Port {
 public:
  SimPort(const b4::sim::Fixture &cu, bool with_cu, const std::atomic<bool> &stop) : sim(cu), stop_(stop) {
    sim.cu_present = with_cu;
    sim.rx_search = true;  // the receiver looks for a control unit (spec 6.10)
    sim.learn_serial = 0;  // nobody presses a key while learning until simulate_remote
  }
  SimPort(const b4::sim::Fixture &cu, bool with_cu, const std::atomic<bool> &stop, bool crowded, int refuse_commands)
      : SimPort(cu, with_cu, stop) {
    sim.crowded = crowded;
    sim.refuse_commands = refuse_commands;
  }
  int read(uint8_t *b, size_t max, uint32_t wait_ms) override {
    const uint32_t end = now() + wait_ms;
    for (;;) {
      const uint32_t t = now();
      sim.tick(t);
      Bytes f;
      while (sim.poll(t, f)) {
        in_.push_back(0);
        in_.insert(in_.end(), f.begin(), f.end());
      }
      if (!in_.empty()) {
        const size_t n = std::min(max, in_.size());
        std::copy(in_.begin(), in_.begin() + n, b);
        in_.erase(in_.begin(), in_.begin() + n);
        return int(n);
      }
      if (int32_t(t - end) >= 0) return 0;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  void write(const uint8_t *f, size_t n) override {
    if (stop_) return;
    writes++;
    Bytes b{0};
    b.insert(b.end(), f, f + n);
    sim.feed(b.data(), b.size(), now());
    in_.insert(in_.end(), b.begin(), b.end());  // single wire: our own frame comes back
  }
  uint32_t now() override { return millis(); }
  b4::sim::Sim sim;
  int writes{0};

 private:
  const std::atomic<bool> &stop_;
  std::deque<uint8_t> in_;
};
#endif

}  // namespace

#ifdef USE_ESP32
// Spec 1.1: a device must release the line in every power state. An interface whose TX stage pulls the line low while
// its GPIO is undriven blocks the bus until the UART is configured, and safe mode or a failed boot never get that far:
// codegen calls this from a static initializer, before app_main. Open drain on a single wire: released, not driven.
bool release_tx_at_boot(int tx, bool open_drain) {
  const auto g = gpio_num_t(tx);
  gpio_reset_pin(g);
  gpio_set_level(g, 1);
  gpio_set_direction(g, open_drain ? GPIO_MODE_INPUT_OUTPUT_OD : GPIO_MODE_OUTPUT);
  return true;
}
#endif

// ---------------- main loop

void Bust4::setup() {
  bus_ = std::make_unique<b4::transport::Bus>(control_unit_ ? b4::link::Addr{0x00, 0x03} : b4::link::ME);
#ifdef USE_BUST4_SIM
  port_ = std::make_unique<SimPort>(sim_ == Simulator::SLIDING   ? b4::sim::sliding()
                                    : sim_ == Simulator::BARRIER ? b4::sim::barrier()
                                                                 : b4::sim::swing(),
                                    sim_ != Simulator::RECEIVER, stop_,
                                    // tool role e2e: discovery among several answers (swing), a refused 04/08 (sliding)
                                    sim_ == Simulator::SWING, sim_ == Simulator::SLIDING ? 1 : 0);
#elif defined(USE_ESP32)
  auto *uart = new UartPort(stop_);
  port_.reset(uart);
  if (!uart->begin(uart_num_, tx_pin_, rx_pin_)) {
    ESP_LOGE(TAG, "UART%d setup failed", uart_num_);
    this->mark_failed();
    return;
  }
#endif
  if (!port_) {
    ESP_LOGE(TAG, "no port for this platform");
    this->mark_failed();
    return;
  }
  io_ = std::make_unique<b4::transport::Blocking>(*bus_, *port_);
  // Receiver writes: remote memory and learn mode (spec 6.3, 6.4); the configuration word only for its switches (6.6).
  std::vector<b4::transport::AllowList::Reg> sets{{0x0A, 0x25}, {0x0A, 0x26}};
  if (!cfg_listeners_.empty()) sets.push_back({0x0A, 0x40});
  policy_ = std::make_unique<b4::transport::AllowList>(std::vector<uint8_t>{}, sets);
  barrier_ = std::make_unique<Barrier>(*policy_, refused_seen_, this);
  read_barrier_ = std::make_unique<Barrier>(b4::roles::read_only(), refused_seen_);
  oxi_ = std::make_unique<b4::roles::OxiClient>(*bus_, b4::link::Addr{uint8_t(rx_addr_ >> 8), uint8_t(rx_addr_)}, *barrier_,
                                                *read_barrier_);
  if (control_unit_) {
    // Separate TX and RX lines do not hear our own frames: no echo to expect.
    emu_ = std::make_unique<b4::roles::Emulator>(*bus_, type_, 12000, tx_pin_ == rx_pin_);
    emu_->on_refused = [this] { refused_seen_ = true; };
    emu_->set_receiver({uint8_t(rx_addr_ >> 8), uint8_t(rx_addr_)});
  }
  if (cu_wanted_ && !control_unit_) {
    // SETs: exactly the registers of writable register entities.
    std::vector<b4::transport::AllowList::Reg> writes;
    for (const auto &t : tuned_) {
      auto same = [&t](const b4::transport::AllowList::Reg &r) { return r.dev == t.dev && r.reg == t.reg; };
      if (std::none_of(param_regs_.begin(), param_regs_.end(), same)) param_regs_.push_back({t.dev, t.reg});
      if (t.writable() && std::none_of(writes.begin(), writes.end(), same)) writes.push_back({t.dev, t.reg});
    }
    menu_wanted_ = !writes.empty();  // a writable register entity: the menu says which registers take writes (spec 4.6)
    if (goto_wanted_) writes.push_back({4, 0x0F});  // the cover's target position (spec 5.2); WriteGate checks its shape
    cu_policy_ = std::make_unique<b4::transport::AllowList>(cu_cmds_, writes);
    cu_gate_ = std::make_unique<WriteGate>(*cu_policy_, *this);
    cu_ = std::make_unique<b4::roles::CuClient>(*bus_, *cu_gate_);
    // Events from the control unit only, whatever their TO (spec 3.4). 129 and up are events or UNKNOWN, not states.
    cu_->on_state = [this](b4::link::Addr from, const b4::proto::StateEvent &e) {
      if (!cu_found_) heard_event_(from);
      if (!cu_found_ || !from.same_node(cu_addr_) || e.state >= 0x80) return;
      cu_watch_(e.state);
      emit_([this, st = e.state] {
        view_.state = st;
        cu_publish_();
      });
    };
    cu_->on_movement = [this](b4::link::Addr from, const b4::proto::MovementEvent &m) {
      if (!cu_found_) heard_event_(from);
      if (!cu_found_ || !from.same_node(cu_addr_)) return;
      if (m.state < 0x80) cu_watch_(m.state);
      // One position and no index (spec 3.5): it is 04/11's value only where 04/11 has no indexes.
      const Move mv{m.state, percent_(pos_desc_, m.position), pos_read_ && !pos_indexed_};
      std::lock_guard<std::mutex> l(mu_);
      if (move_ && move_at_ == emitted_) {
        *move_ = mv;
        return;
      }
      move_ = std::make_shared<Move>(mv);
      events_.push_back([this, mp = move_] {
        if (mp->state < 0x80) view_.state = mp->state;
        if (mp->pos && !view_.position.empty()) view_.position[0] = mp->pct;
        cu_publish_();
      });
      move_at_ = ++emitted_;
    };
  }
  ready_ = !control_unit_;
  bus_->set_tap([this](char d, const uint8_t *f, size_t n, uint32_t now) { tap_(d, f, n, now); });
  if (read_at_boot_) read_remotes();
  if (!cfg_listeners_.empty()) post_([this](uint32_t now) { cfg_read_(now); }, true, "settings", true, true);
}

// The bus task starts with the first loop. The select's hooks are in place before any setup (codegen).
void Bust4::start_() {
  started_ = true;
#ifdef USE_ESP32
  esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
  cfg.stack_size = 8192;
  cfg.prio = 5;  // above the main loop task
  cfg.thread_name = "bust4";
  esp_pthread_set_cfg(&cfg);
#endif
  thread_ = std::thread([this] { run_(); });
#ifdef USE_ESP32
  cfg = esp_pthread_get_default_config();
  esp_pthread_set_cfg(&cfg);  // later threads of this task get the defaults again
#endif
}

void Bust4::dump_config() {
  ESP_LOGCONFIG(TAG, "BusT4:");
  if (sim_ != Simulator::OFF) {
    ESP_LOGCONFIG(TAG, "  Simulator%s", sim_ == Simulator::WITH_CONTROL_UNIT ? " with a control unit" : "");
  } else if (tx_pin_ == rx_pin_) {
    ESP_LOGCONFIG(TAG, "  Pin: GPIO%d (single wire), UART%d", tx_pin_, uart_num_);
  } else {
    ESP_LOGCONFIG(TAG, "  TX: GPIO%d, RX: GPIO%d, UART%d", tx_pin_, rx_pin_, uart_num_);
  }
  ESP_LOGCONFIG(TAG, "  Role: %s", control_unit_ ? "control_unit" : "tool");
  if (control_unit_) ESP_LOGCONFIG(TAG, "  Automation type: 0x%02X", type_);
  ESP_LOGCONFIG(TAG, "  Receiver: %04X", rx_addr_);
  if (cu_wanted_ && cu_shown_ >= 0) ESP_LOGCONFIG(TAG, "  Control unit: %04X", cu_shown_);
  else if (cu_wanted_) ESP_LOGCONFIG(TAG, "  Control unit: discovered at start");
}

void Bust4::on_shutdown() {
  stop_ = true;
  if (thread_.joinable()) thread_.join();
}

void Bust4::loop() {
  if (!started_) start_();
  std::deque<std::function<void()>> ev;
  {
    std::lock_guard<std::mutex> l(mu_);
    ev.swap(events_);
    move_.reset();  // taken: the next movement event is queued anew
  }
  for (auto &fn : ev) fn();
}

void Bust4::emit_(std::function<void()> fn) {
  std::lock_guard<std::mutex> l(mu_);
  events_.push_back(std::move(fn));
  emitted_++;
}

void Bust4::message_(std::string text) {
  emit_([this, text] {
    ESP_LOGI(TAG, "%s", text.c_str());
    for (auto *t : message_t_) t->trigger(text);
  });
}

// Room for one more command: none once the hub failed (its bus task never runs) or while the queue is full. Only the
// main loop adds commands, so a command checked here is accepted by post_.
bool Bust4::room_(const char *what, bool bounded) {
  if (this->is_failed()) {
    if (!failed_logged_) ESP_LOGE(TAG, "%s: the hub failed, nothing is sent", what);
    failed_logged_ = true;
    return false;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    if (!bounded || cmds_.size() < MAX_CMDS) return true;
  }
  message_(std::string(what) + ": busy");
  return false;
}

bool Bust4::post_(Cmd fn, bool tx, const char *what, bool bounded, bool rx, bool cu, bool motion, bool go_to) {
  if (!room_(what, bounded)) return false;
  std::lock_guard<std::mutex> l(mu_);
  cmds_.push_back({std::move(fn), tx, what, motion, rx, cu, go_to});
  if (rx) rx_queued_++;
  if (cu) cu_queued_++;
  return true;
}

// A receiver write runs only when it can run now: one at a time (a new learn replaces a running one), and only once
// the bus may transmit.
bool Bust4::may_write_(const char *what, bool learn) {
  const char *why = refused_ ? "not sent, a control unit is on the bus"
                    : !ready_ ? "not ready, the bus is being checked for a control unit"
                    : editing_ || writing_ || (!learn && learns_ > 0) ? "busy"
                    : user_rx_ ? "busy, the Gate Console is using the receiver"
                               : nullptr;
  if (why) message_(std::string(what) + ": " + why);
  return !why;
}

bool Bust4::slot_ok_(const char *what, int slot) {
  if (slot >= 0 && slot < b4::roles::SLOT_COUNT) return true;
  message_(std::string(what) + (slot < 0 ? ": no remote selected" : ": no slot " + std::to_string(slot)));
  return false;
}

// Bus task: the remove or enable change is over, before its message.
void Bust4::edit_done_() {
  emit_([this] { editing_ = false; });
}

std::string Bust4::label_(int slot, const std::string &label) const {
  if (!label.empty()) return label;
  if (label_of_) {
    std::string s = label_of_(slot);
    if (!s.empty()) return s;
  }
  return "slot " + std::to_string(slot);
}

std::string Bust4::function_(const b4::proto::Remote &r) const {
  if (function_of_) return function_of_(r);
  if (!r.cmd && !r.key) return "Mode I";
  return "cmd " + std::to_string(r.cmd);
}

void Bust4::read_remotes() {
  if (!ready_) {  // one read waits for the bus, however often it is asked for
    if (read_deferred_) return;
    read_deferred_ = true;
  }
  post_([this](uint32_t now) { read_list_(now); }, true, "read", true, true);
}

void Bust4::learn(int32_t command, uint32_t duration_ms) {
  // 0 Mode I, 1-15 a Mode II command (spec 6.7); a lambda is not checked at config time, and a wider value would be
  // cut to its low nibble in the record.
  if (command < 0 || command > 15)
    return message_("add: command " + std::to_string(command) + " is not 0-15, nothing sent");
  if (!may_write_("add", true) || !room_("add", true)) return;
  const uint32_t gen = ++learn_gen_;
  post_([this, cmd = uint8_t(command), duration_ms, gen](uint32_t now) { learn_(cmd, duration_ms, gen, now); }, true, "add", true,
        true);
  learning_ = true;
  learns_++;
}

void Bust4::learn_stop() {
  learning_ = false;
  learn_gen_++;
  post_([this](uint32_t) { learn_cancel_(); }, false, "add", false);  // never dropped
}

void Bust4::remove_remote(int slot, const std::string &label, int32_t serial) {
  if (!slot_ok_("remove", slot) || !may_write_("remove", false)) return;
  const std::string name = label_(slot, label);
  editing_ = post_(
      [this, slot, name, serial](uint32_t now) {
        // The slot read again inside the erase: FF x its record's length (spec 6.3), only if it holds that remote.
        oxi_->erase(slot, serial, [this, name](const b4::roles::Written &w) {
          edit_done_();
          rx_failed_(w.error);
          message_(w.error ? std::string("remove: ") + w.error : "removed " + name);
          read_list_(bus_->now());
        }, now);
      },
      true, "remove", true, true);
}

void Bust4::set_remote_enabled(int slot, int enabled, const std::string &label, int32_t serial) {
  if (!slot_ok_("disable", slot) || !may_write_("disable", false)) return;
  const std::string name = label_(slot, label);
  editing_ = post_(
      [this, slot, enabled, name, serial](uint32_t now) {
        auto set = [this, slot, name, serial](bool on, uint32_t t) {
          oxi_->set_enabled(slot, serial, on, [this, name](const b4::roles::Written &w) {
            edit_done_();
            rx_failed_(w.error);
            if (w.error == b4::transport::NO_REPLY) message_("disable: no reply");
            else if (w.error) message_(std::string("disable: ") + w.error);
            else message_((w.changed ? "toggled " : "unchanged ") + name);
            read_list_(bus_->now());
          }, t);
        };
        if (enabled >= 0) return set(enabled, now);
        // Toggle: the opposite of what the receiver holds; the disable bit is the serial's top bit (spec 9.5).
        oxi_->read_slot(slot, [this, set](const b4::roles::Slot &s) {
          if (s.error || s.empty) {
            edit_done_();
            rx_failed_(s.error);
            message_(s.error == b4::transport::NO_REPLY ? std::string("disable: no reply")
                                                        : std::string("disable: ") + (s.error ? s.error : "slot is empty"));
            return read_list_(bus_->now());
          }
          set(s.record.size() > 2 && (s.record[2] & 0x80), bus_->now());
        }, now);
      },
      true, "disable", true, true);
}

void Bust4::set_state(uint8_t state) {
  if (!control_unit_) {
    ESP_LOGW(TAG, "set_state: only in the control_unit role");
    return;
  }
  if (state == last_state_) return;
  if (post_([this, state](uint32_t now) { emu_->set_state(state, now); }, false, "state")) last_state_ = state;
}

void Bust4::set_config_bit(int bit, bool on) {
  if (bit < 0 || bit > 15 || !(cfg_bits_ & (1u << bit))) {
    message_("setting: bit " + std::to_string(bit) + " has no switch");
    return;
  }
  if (cfg_word_ < 0) {
    message_("setting: not read yet");
    return;
  }
  const char *name = b4::proto::config_bit_name(uint8_t(bit));
  const std::string text = std::string(name ? name : "bit " + std::to_string(bit)) + (on ? ": on" : ": off");
  if (!may_write_("setting", false) ||
      !(editing_ = post_(
            [this, bit, on, text](uint32_t now) {
              oxi_->set_config_bit(bit, on, [this, text](const b4::roles::ConfigWritten &w) {
                edit_done_();
                message_(w.error ? std::string("setting: ") + w.error : text);
                // The switches show the word read back, matched or not; without one, the word read again.
                if (w.observed < 0) return cfg_read_(bus_->now());
                cfg_retry_ = false;
                cfg_quick_ = 0;
                emit_([this, word = w.observed] {
                  cfg_word_ = word;
                  cfg_publish_();
                });
              }, now);
            },
            true, "setting", true, true)))
    cfg_publish_();  // refused: the switch shows the word as it was
}

void Bust4::cfg_publish_() {
  if (cfg_word_ >= 0)
    for (auto &fn : cfg_listeners_) fn(uint16_t(cfg_word_));
}

void Bust4::simulate_receiver(bool refuse_config_writes, bool apply_refused, uint32_t silent_ms, int set_budget) {
#ifdef USE_BUST4_SIM
  post_(
      [this, refuse_config_writes, apply_refused, silent_ms, set_budget](uint32_t now) {
        auto &sim = static_cast<SimPort &>(*port_).sim;
        sim.rx_set_budget = set_budget;
        sim.refuse_config_sets = refuse_config_writes;
        sim.apply_refused_config_sets = apply_refused;
        sim.config_silent_until = now + silent_ms;
      },
      false, "simulate");
#endif
}

void Bust4::simulate_relist(bool on) {
#ifdef USE_BUST4_SIM
  post_([this, on](uint32_t) { static_cast<SimPort &>(*port_).sim.relist = on; }, false, "simulate");
#endif
}

void Bust4::simulate_param_write(uint8_t reg, uint32_t value) {
#ifdef USE_BUST4_SIM
  for (auto &t : tuned_) {
    if (t.reg != reg || !cu_) continue;
    b4::roles::Param p = t.param;
    p.writable = true;
    post_(
        [this, p, index = t.index, value](uint32_t now) {
          write_gen_ = gen_;  // past the connection check: what is left is the policy
          cu_->write_param(cu_addr_, p, index, value, false, [this](const b4::roles::WriteResult &w) {
            message_(std::string("simulated write: ") + (w.error ? w.error : "set"));
          }, now);
        },
        true, "simulate");
    return;
  }
#endif
}

void Bust4::simulate_key(uint8_t value, bool mode2, uint32_t hold_ms) {
#ifdef USE_BUST4_SIM
  post_([this, value, mode2, hold_ms](uint32_t now) { static_cast<SimPort &>(*port_).sim.press_key(value, now, mode2, hold_ms); },
        false, "simulate");
#endif
}

void Bust4::simulate_remote(uint32_t serial) {
#ifdef USE_BUST4_SIM
  post_([this, serial](uint32_t) { static_cast<SimPort &>(*port_).sim.learn_serial = serial; }, false, "simulate");
#endif
}

void Bust4::simulate_control_unit(bool present, bool after_status) {
#ifdef USE_BUST4_SIM
  post_(
      [this, present, after_status](uint32_t now) {
        auto &sim = static_cast<SimPort &>(*port_).sim;
        sim.vanish_after_status = after_status;
        if (present) sim.cu_appears(now);
        else sim.cu_present = false;
      },
      false, "simulate");
#endif
}

// ---------------- bus task

// The configuration word for its switches (spec 6.6). After a failed read, or a receiver operation without a reply
// (it may be another receiver now), the word is read again on the receiver's next frame: once at once, then at most
// once a minute until a read goes through. On failure the switches show the word read before, if any.
void Bust4::cfg_read_(uint32_t now) {
  if (!oxi_) return;
  cfg_retry_ = false;
  cfg_at_ = now;
  oxi_->read_config([this](const b4::roles::Config &c) {
    if (c.error) {
      cfg_retry_ = cfg_retry_ || c.error != b4::transport::CANCELLED;
      message_(std::string("settings: ") + c.error);
      return emit_([this] { cfg_publish_(); });
    }
    cfg_retry_ = false;
    cfg_quick_ = 0;
    emit_([this, word = c.word] {
      cfg_word_ = word;
      cfg_publish_();
    });
  }, now, b4::roles::ConfigRead::WORD);
}

void Bust4::remotes_read(std::vector<RemoteSlot> rows) {
  emit_([this, rows = std::move(rows)] {
    for (auto &fn : listeners_) fn(rows);
    for (auto *t : remotes_t_) t->trigger(rows);
  });
}

void Bust4::receiver_changed() {
  if (listeners_.empty() && remotes_t_.empty()) return;
  post_([this](uint32_t now) { read_list_(now); }, true, "read", true, true);
}

void Bust4::receiver_settings_changed() {
  if (cfg_listeners_.empty()) return;
  post_([this](uint32_t now) { cfg_read_(now); }, true, "read", true, true);
}

void Bust4::receiver_word(uint16_t word) {
  if (cfg_listeners_.empty()) return;
  cfg_retry_ = false;
  cfg_quick_ = 0;
  emit_([this, word] {
    cfg_word_ = word;
    cfg_publish_();
  });
}

void Bust4::rx_failed_(const char *error) {
  if (cfg_bits_ && (error == b4::transport::NO_REPLY || error == b4::transport::NO_ACK)) cfg_retry_ = true;
}

bool Bust4::may_tx_() const { return !emu_ || emu_->mode() == b4::roles::Emulator::Mode::RUNNING; }

void Bust4::run_() {
  t0_ = port_->now();
  if (emu_) emu_->start(t0_);
  if (cu_) {
    cu_started_ = t0_;
    cu_start_(t0_);
  }
  while (!stop_) step_();
}

// Stops asked so far, ours (each one, sent or still pending, coalesced or not) and any other client's on the bus: a
// command stamped with it runs only if no Stop was asked after it. As the console's stops_now().
uint32_t Bust4::stops_now_() {
  std::lock_guard<std::mutex> s(stop_mu_);
  return stop_asked_.load() + bus_->stops() - own_stops_;
}

void Bust4::flush_stop_(uint32_t now) {
  std::lock_guard<std::mutex> s(stop_mu_);  // stops_now_ sees both counts or neither
  if (!stop_pending_.exchange(false)) return;
  const uint32_t before = bus_->stops();
  cu_command_(0x02, now);
  own_stops_ += bus_->stops() - before;  // one the bus refused stays counted in stop_asked_: the stamp never goes back
}

void Bust4::step_() {
  // A Stop posted meanwhile reaches the bus before it picks its next frame: it goes first (spec 3.2).
  io_->run_step(b4::transport::Blocking::MAX_READ_MS, [this](uint32_t now) {
    flush_stop_(now);
    if (user_) user_->bus_step(now);
  });
  const uint32_t now = port_->now();
  // The two receiver clients never run at once: ours waits while the BusUser's runs (its own waits for ours)
  const bool user_rx = user_ && user_->bus_receiver_busy();
  user_rx_ = user_rx;
  // The same for the control unit: our register reads and writes wait while the BusUser's client runs
  const bool user_cu = user_ && user_->bus_cu_busy();
  user_cu_ = user_cu;
  if (const uint32_t id = goto_cancel_.exchange(0); id && cu_) cu_->cancel(b4::roles::OpId(id));
  if (refused_seen_ && oxi_) {
    oxi_.reset();  // withdraws its request: nothing more from the control unit's address
    session_.reset();
    refused_ = true;
    emit_([this] {
      ESP_LOGW(TAG, "A control unit is on the bus: the control_unit role stays silent");
      learning_ = false;
      learns_ = 0;
      editing_ = false;
      for (auto *t : refused_t_) t->trigger();
    });
    message_("refused: a control unit is on the bus");
  }
  std::deque<Queued> todo;
  {
    std::lock_guard<std::mutex> l(mu_);
    todo.swap(cmds_);
  }
  flush_stop_(now);  // a Stop asked before a command taken here is counted before it runs: its stamp matches
  std::deque<Queued> later;
  for (auto &c : todo) {
    // A go-to does not wait for the console's client: it is refused now, not queued for minutes
    if (c.go_to && user_cu) {
      if (c.cu) cu_queued_--;
      message_("go to position: busy, the Gate Console is using the control unit");
      continue;
    }
    const bool wait = (c.tx && oxi_ && (!may_tx_() || (c.rx && user_rx))) || (c.cu && user_cu);
    if (c.rx && !wait) rx_queued_--;
    if (c.cu && !wait) cu_queued_--;
    if (c.tx && !oxi_) message_(std::string(c.what) + ": not sent, a control unit is on the bus");
    else if (wait) later.push_back(std::move(c));
    else c.fn(now);
  }
  if (!later.empty()) {
    std::lock_guard<std::mutex> l(mu_);
    cmds_.insert(cmds_.begin(), std::make_move_iterator(later.begin()), std::make_move_iterator(later.end()));
  }
  if (emu_) emu_->tick(now);
  if (oxi_) oxi_->tick(now);
  if (cu_) cu_->tick(now);  // ends a go_to's moved window (spec 5.2)
  if (!ready_ && oxi_ && may_tx_()) ready_ = true;
  if (cfg_retry_ && rx_heard_ && oxi_ && may_tx_() && !user_rx && (cfg_quick_ < 1 || now - cfg_at_ >= RETRY_MS)) {
    cfg_quick_++;
    cfg_read_(now);
  }
  rx_heard_ = false;
  // Back after silence: read at once. A unit that answered but failed a read (refused, busy): once on its next frame,
  // then at most once a minute, or a unit refusing a read every time would be read again on each of its frames.
  if (cu_ && !cu_busy_ && !cu_retry_ && !cu_gone_) cu_quick_ = 0;  // the last read went through
  if (cu_ && !cu_busy_ && !user_cu &&
      ((cu_back_ && (cu_gone_ || cu_quick_ < 1 || now - cu_started_ >= RETRY_MS)) ||
       (cu_search_ && cu_heard_ && now - cu_started_ >= DISCOVER_MS))) {
    if (cu_retry_ && !cu_gone_) cu_quick_++;
    cu_back_ = cu_heard_ = cu_gone_ = cu_retry_ = false;  // gone again if this read gets no reply
    cu_started_ = now;
    cu_start_(now);
  }
#ifdef USE_BUST4_SIM
  const auto &sim = static_cast<SimPort &>(*port_).sim;
  sim_tx_ = static_cast<SimPort &>(*port_).writes;
  sim_state_ = sim.rx_heard_state;
  sim_arms_ = sim.rx_arms;
  sim_slot_sets_ = sim.rx_slot_sets;
  sim_cfg_gets_ = sim.rx_config_gets;
  sim_cfg_sets_ = sim.rx_config_sets;
  sim_cu_sets_ = sim.cu_sets;
  sim_first_cu_ms_ = sim.heard_cu ? int(sim.heard_cu_at - t0_) : -1;
#endif
  const KeyAction a = keys_.tick(now);
  if (a.kind != KeyAction::NONE) key_(a);
}

void Bust4::tap_(char dir, const uint8_t *f, size_t n, uint32_t now) {
  if (user_) user_->bus_tap(dir, f, n, now);
  if (emu_) emu_->tap(dir, f, n, now);
  if (oxi_) oxi_->tap(dir, f, n, now);
  if (cu_ && dir == '<') {  // received: never our own frame
    const b4::link::View v{f, n};
    // From the unit: a sign of life, except a reply to one of our requests, which reports through that request.
    const bool reply = b4::proto::is_dmp(v) && !b4::proto::is_request(v) && v.to().same_node(bus_->me());
    if (cu_found_ && v.from().same_node(cu_addr_)) cu_back_ = cu_back_ || (!reply && (cu_gone_ || cu_retry_));
    // Discovery again only on a control unit's own event (sender 04, spec 3.4, 3.5), not on any frame: a receiver's
    // search or a key press would start a WHO each time
    else if (v.proto() == b4::link::DEP && v.msg_len() >= 2 && v.msg()[0] == 0x04) cu_heard_ = true;
    cu_->tap(dir, f, n, now);
  }
  b4::proto::KeyEvent e;
  const bool from_rx = dir == '<' && b4::link::View{f, n}.from().same_node({uint8_t(rx_addr_ >> 8), uint8_t(rx_addr_)});
  rx_heard_ = rx_heard_ || from_rx;
  if (from_rx && b4::proto::parse_key_event(b4::link::View{f, n}, e)) {
    KeyAction ended;
    const KeyAction a = keys_.feed(e, now, &ended);
    if (ended.kind != KeyAction::NONE) key_(ended);
    if (a.kind != KeyAction::NONE) key_(a);
  }
}

void Bust4::key_(const KeyAction &a) {
  char text[40];
  const char *event = a.kind == KeyAction::PRESS ? "press" : a.kind == KeyAction::HOLD ? "hold" : "release";
  if (a.kind == KeyAction::PRESS) snprintf(text, sizeof text, "press %s %02X", a.mode2 ? "cmd" : "mask", a.value);
  else if (a.kind == KeyAction::HOLD) snprintf(text, sizeof text, "hold");
  else snprintf(text, sizeof text, "release after %.1f s", a.duration / 1000.0f);
  const std::string ev = event;
  {
    std::lock_guard<std::mutex> l(mu_);
    if (events_.size() >= MAX_EVENTS) {  // the main loop fell behind: a bounded backlog, the drop counted
      keys_dropped_++;
      return;
    }
  }
  if (keys_dropped_) {
    message_(std::to_string(keys_dropped_) + " key events dropped: the main loop fell behind");
    keys_dropped_ = 0;
  }
  emit_([this, ev, a] {
    for (auto *t : key_t_) t->trigger(ev, a.mode2, a.value, a.duration);
    for (auto &fn : key_listeners_) fn(a);
  });
  message_(text);
}

// The list: slots from 0, up to EMPTY_RUN empty ones in a row past the last record. One read at a time; a request
// during a read reads again after it.
void Bust4::read_list_(uint32_t) {
  if (!oxi_) return;
  if (reading_) {
    reread_ = true;
    return;
  }
  reading_ = true;
  read_from_(0, 0, std::make_shared<std::vector<RemoteSlot>>());
}

void Bust4::read_from_(int n, int empties, std::shared_ptr<std::vector<RemoteSlot>> rows) {
  auto finish = [this, rows](const char *err, int at) {
    rx_failed_(err);
    if (err && at == 0) message_(err == b4::transport::NO_REPLY ? std::string("read: no reply") : std::string("read: ") + err);
    else if (err) emit_([at, err] { ESP_LOGW(TAG, "slot %d: %s, the list shown is the one before", at, err); });
    // Only a whole list replaces the one shown: a read cut short would look like remotes removed
    if (!err)
      emit_([this, rows] {
        for (auto &fn : listeners_) fn(*rows);
        for (auto *t : remotes_t_) t->trigger(*rows);
      });
    reading_ = false;
    if (reread_ && oxi_) {
      reread_ = false;
      read_list_(bus_->now());
    }
  };
  oxi_->read_slot(n, [this, n, empties, rows, finish](const b4::roles::Slot &s) {
    if (s.error) return finish(s.error, n);
    int e = empties + 1;
    if (!s.empty && s.known_layout) {
      rows->push_back({n, s.remote});
      e = 0;
    }
    if (e >= b4::roles::LIST_EMPTY_RUN || n + 1 >= b4::roles::SLOT_COUNT) return finish(nullptr, n);
    read_from_(n + 1, e, rows);
  }, bus_->now());
}

// Learn as one session (spec 6.4): the first report becomes a record, learn mode ends, the record goes to the first
// free slot, the list is read again. Stopped or replaced before it ran (an older generation), it does nothing.
void Bust4::learn_(uint8_t cmd, uint32_t duration_ms, uint32_t gen, uint32_t now) {
  if (gen != learn_gen_) {
    emit_([this] { learns_--; });
    return;
  }
  learn_cancel_();  // a new learn replaces the running one
  auto s = std::make_shared<LearnSession>();
  s->gen = gen;
  session_ = s;
  s->id = oxi_->learn(
      duration_ms,
      [this, cmd, s](const b4::proto::LearnReport &r) {
        if (s->got || s->cancelled) return;
        s->got = true;
        s->rec = b4::roles::record_from_learn(r, cmd);
        s->key = r.key;
        b4::proto::Remote m;
        b4::proto::parse_record(s->rec.data(), s->rec.size(), m);
        char serial[8];
        snprintf(serial, sizeof serial, "%06" PRIX32, r.serial);
        s->text = std::string("added ") + serial + " " + function_(m);
        oxi_->cancel(s->id);  // learn mode ends now; the store waits for that
      },
      // Stored only once learn mode is confirmed off (SET 0A/26 00 acknowledged), as the console does.
      [this, s](const b4::roles::LearnEnd &e) {
        rx_failed_(e.error);
        if (s->got && !s->cancelled && (!e.stopped || e.error)) {
          message_("add: learn mode not confirmed off, nothing stored");
        } else if (s->got && !s->cancelled && s->rec.empty()) {  // spec 6.3: a Mode II key is channel 1, 2 or 3
          message_("add: key " + std::to_string(s->key) + " is not a single channel, nothing stored");
        } else if (s->got && !s->cancelled) {
          s->storing = true;
          store_gen_ = s->gen;
          s->store = oxi_->store(s->rec, b4::roles::FIRST_FREE, [this, s](const b4::roles::Written &w) {
            s->storing = false;
            if (w.error != b4::transport::CANCELLED) {  // withdrawn unsent by a stop: nothing changed
              rx_failed_(w.error);
              if (w.error) {
                message_(std::string("add: ") + w.error);
              } else {
                emit_([this, rec = s->rec, slot = w.slot] {
                  for (auto *t : learned_t_) t->trigger(rec, slot);
                });
                message_(s->text);
              }
              read_list_(bus_->now());
            }
            learn_over_(s);
          }, bus_->now());
        } else if (e.error && e.error != b4::transport::CANCELLED) {
          message_(std::string("add: ") + e.error);
        } else if (!s->got && !s->cancelled) {
          message_("add: timed out");
        }
        s->learn_done = true;
        learn_over_(s);
      },
      now);
}

// Stop the running session: learn mode ends, a store not sent yet is withdrawn (one already sent reports its outcome).
void Bust4::learn_cancel_() {
  auto s = session_;  // the callbacks below may end it
  if (!s || !oxi_) return;
  s->cancelled = true;
  oxi_->cancel(s->id);
  oxi_->cancel(s->store);
}

// Over once learn mode ended and the store, if any, reported. learning() turns false only for the current generation.
void Bust4::learn_over_(const std::shared_ptr<LearnSession> &s) {
  if (!s->learn_done || s->storing) return;
  if (session_ == s) session_.reset();
  emit_([this, gen = s->gen] {
    learns_--;
    if (gen == learn_gen_) learning_ = false;
  });
}

}  // namespace esphome::bust4

namespace esphome::bust4 {

// ---------------- control unit (role tool)

// 04/11 as % of its descriptor's range (spec 4.5), a full-width range included: where the descriptor puts the value,
// not how far the gate has travelled. NaN without a descriptor or a range.
float Bust4::percent_(const b4::proto::Desc &d, uint32_t raw) {
  if (!d.ok || !d.has_range || d.max <= d.min) return NAN;
  const float p = (float(raw) - float(d.min)) * 100.0f / float(d.max - d.min);
  return std::min(100.0f, std::max(0.0f, p));
}

void Bust4::command(uint8_t cmd) {
  if (!cu_) {
    ESP_LOGW(TAG, "command: no control unit entity (role tool)");
    return;
  }
  if (cmd == 0x02) {  // coalesced: one pending Stop, never dropped
    if (!room_("Stop", false)) return;
    bool dropped = false;
    {
      std::lock_guard<std::mutex> l(mu_);
      for (auto it = cmds_.begin(); it != cmds_.end();) {
        if (!it->motion) {
          ++it;
          continue;
        }
        if (it->cu) cu_queued_--;
        else cu_inflight_--;
        dropped = true;
        it = cmds_.erase(it);
      }
      ++stop_asked_;
      stop_pending_ = true;
    }
    if (dropped) message_("command dropped by Stop");
    return;
  }
  const char *name = b4::proto::command_name(cmd);
  if (cu_inflight_ >= MAX_INFLIGHT) return message_(std::string(name ? name : "command") + ": busy");
  if (!room_("command", true)) return;
  cu_inflight_++;
  const uint32_t stops = stops_now_();  // a Stop from any client after this call drops the command, as go_to
  std::lock_guard<std::mutex> l(mu_);
  cmds_.push_back({[this, cmd, stops](uint32_t now) {
                     if (stops_now_() != stops) {
                       cu_inflight_--;
                       return message_("command dropped by Stop");
                     }
                     cu_command_(cmd, now);
                   },
                   true, "command", true});
}

// Main loop: the cover's target position (spec 5.2). One SET, never repeated; the unit's GET must have said it has
// 04/0F. A Stop drops it before it goes out, like a run command.
void Bust4::go_to(uint32_t leaf1, uint32_t leaf2) {
  if (!cu_ || control_unit_) {
    message_("go to position: no control unit entity (role tool)");
    return;
  }
  if (leaf1 > 1000 || (leaf2 > 1000 && leaf2 != 0xFFFF)) {
    message_("go to position: target out of range");
    return;
  }
  // Refused, not queued, while the console holds the control unit (the 7c/7d pattern for hub writes)
  if (user_cu_) return message_("go to position: busy, the Gate Console is using the control unit");
  const uint32_t gen = gen_;
  const uint32_t stops = stops_now_();  // a Stop from any client after this call refuses the target (spec 5.2)
  Cmd fn = [this, leaf1, leaf2, gen, stops](uint32_t now) {
    if (stops_now_() != stops) return message_("go to position: not sent, a Stop came after the request");
    if (user_cu_) return message_("go to position: busy, the Gate Console is using the control unit");
    if (cu_gone_) return message_("go to position: not sent, the control unit is gone");
    if (!cu_found_) return message_("go to position: not sent, no control unit found");
    if (gen != gen_) return message_("go to position: not sent, the control unit came back since the request");
    write_gen_ = gen;  // a SET of this connection, checked by WriteGate
    goto_op_.store(uint32_t(cu_->go_to(cu_addr_, leaf1, leaf2, [this](const b4::roles::GotoResult &g) {
      if (g.error) {
        message_(std::string("go to position: ") + g.error);
        // spec 4.3, 9.2: a refused or unacknowledged SET is read back once, a user-started look
        if (g.error == b4::roles::REFUSED || g.error == b4::transport::NO_ACK) cu_positions_(nullptr);
      } else if (!g.moved) {
        message_("go to position: sent, no movement seen (spec 5.2)");
        cu_positions_(nullptr);
      } else {
        message_("go to position: sent, moving");
      }
    }, now)));
  };
  // One pending go-to: a new position call replaces one still waiting here or in the client (a slider drag), once the
  // new one has its place in the queue (a full queue keeps the old one)
  if (!room_("go to position", true)) return;
  std::lock_guard<std::mutex> l(mu_);
  for (auto it = cmds_.begin(); it != cmds_.end();) {
    if (!it->go_to) {
      ++it;
      continue;
    }
    cu_queued_--;
    it = cmds_.erase(it);
  }
  if (const uint32_t old = goto_op_.exchange(0); old) goto_cancel_.store(old);
  cmds_.push_back({std::move(fn), true, "go to position", true, false, true, true});
  cu_queued_++;
}

void Bust4::cu_publish_() {
  for (auto &fn : cu_listeners_) fn(view_);
  if (view_.available != shown_available_ || gen_ != shown_gen_) {
    shown_available_ = view_.available;
    shown_gen_ = gen_;
    for (auto &t : tuned_) t.fn(t, shows_(t));
  }
}

// A new connection: the unit was marked gone, or a boot or reconnect read starts; a unit that answers again may be
// another one. Nothing read before counts: register entities show nothing and take no write until their own
// descriptor and value were read again, the command list, menu, 04/10 and 04/11's descriptor are read again.
void Bust4::cu_bump_() {
  gen_++;
  if (cu_found_) cu_->forget(cu_addr_);
  cu_ident_ = false;
  menu_read_ = false;
  menu_.clear();
  pos_read_ = false;
  emit_([this] {
    view_.listed = false;
    view_.goto_supported = view_.goto_single = false;  // the next unit may be another one (spec 5.2)
    view_.position.clear();  // nor its positions and state: the new connection reads its own
    view_.state = -1;
    view_.last = -1;
    cu_publish_();
  });
}

// Boot, reconnect, or discovery again: the reads the entities need, then only listening.
void Bust4::cu_start_(uint32_t now) {
  cu_bump_();
  cu_busy_ = true;
  if (cu_found_) cu_read_(now);
  else cu_discover_(now);
}

// WHO to everyone (spec 4.5): the node that reports type 04 is the control unit, whichever answered first. The client
// leaves out replies from a broadcast or wildcard address (spec 2.3).
void Bust4::cu_discover_(uint32_t now) {
  cu_search_ = false;
  cu_->discover(
      [this](const b4::roles::Discovery &d) {
        std::vector<b4::link::Addr> cus;
        for (const auto &n : d.nodes)
          if (n.type == 0x04) cus.push_back(n.addr);
        if (cus.empty()) {
          cu_busy_ = false;
          cu_search_ = true;  // the next event from a control unit starts it again: no polling
          cu_heard_ = false;
          // A Stop took the line during the WHO window: not a discovery that found none, so not counted in DISCOVER_MS
          if (d.error == b4::transport::INTERRUPTED) {
            cu_started_ = bus_->now() - DISCOVER_MS;
            return message_("control unit: discovery cut short by a Stop");
          }
          return message_("control unit: none answered");
        }
        cu_addr_ = cus[0];
        cu_found_ = true;
        emit_([this, a = cus[0]] { cu_shown_ = a.a << 8 | a.e; });
        char text[96];
        int k = snprintf(text, sizeof text, "control unit at %02X%02X", cus[0].a, cus[0].e);
        if (cus.size() > 1) {
          k += snprintf(text + k, sizeof text - k, "; %u answered, the first is used:", unsigned(cus.size()));
          for (const auto &a : cus)
            if (k < int(sizeof text)) k += snprintf(text + k, sizeof text - k, " %02X%02X", a.a, a.e);
        }
        message_(text);
        cu_read_(bus_->now());
      },
      now);
}

// What the entities need, in this order: the command list 04/08 until it was read, 04/01, the positions 04/11 with
// their descriptor, the menu if a register entity writes (spec 4.6), each register entities show (spec 4.5, 8.1). No
// reply ends it (the unit is gone); another failure goes on and reads again on the next frame from the unit.
void Bust4::cu_read_(uint32_t now) {
  auto params = [this] {
    if (cu_gone_) {
      cu_busy_ = false;
      return;
    }
    cu_params_(0, [this] { cu_busy_ = false; });
  };
  auto menu = [this, params] { cu_menu_(params); };
  auto positions = [this, menu] {
    if (!(cu_needs_ & NEED_POSITIONS)) return menu();
    cu_positions_(menu);
  };
  // 04/0F, a boot/reconnect read a configured cover needs (spec 5.2)
  auto goto_ = [this, positions] {
    if (!(cu_needs_ & NEED_GOTO)) return positions();
    cu_goto_(positions);
  };
  auto status = [this, goto_] {
    if (!(cu_needs_ & NEED_STATUS)) return goto_();
    cu_->status(cu_addr_, [this, goto_](const b4::roles::Status &s) {
      if (!s.error) cu_status_(s);
      else cu_failed_("status", s.error);
      if (s.error == b4::transport::NO_REPLY) cu_busy_ = false;
      else goto_();
    }, bus_->now());
  };
  if (!(cu_needs_ & NEED_COMMANDS) || cu_ident_) return status();
  cu_->commands(cu_addr_, [this, status](const char *error) {
    if (!error) {
      cu_ident_ = true;
      emit_([this] { view_.listed = true; });
    } else {
      cu_failed_("command list", error);
    }
    if (error == b4::transport::NO_REPLY) cu_busy_ = false;
    else status();
  }, now);
}

void Bust4::cu_status_(const b4::roles::Status &s) {
  cu_gone_ = false;
  cu_watch_(s.state);
  const int last = s.raw.size() > 2 ? s.last : -1;  // a short reply has no last manoeuvre (spec 8.1)
  emit_([this, st = s.state, last] {
    view_.available = true;
    if (st < 0x80) view_.state = st;
    view_.last = last;
    cu_publish_();
  });
}

// 04/11, each index as its reply comes in; a failed index is NaN in its own place (spec 4.4).
void Bust4::cu_positions_(std::function<void()> then) {
  cu_->positions(
      cu_addr_,
      [this, then](const b4::roles::Positions &ps) {
        if (ps.error) cu_failed_("position", ps.error);
        if (then) then();
      },
      bus_->now(),
      [this](const b4::proto::Desc &d, size_t i, const b4::roles::Position &p) { pos_seen_(d, i, p); });
}

void Bust4::pos_seen_(const b4::proto::Desc &d, size_t i, const b4::roles::Position &p) {
  if (p.error == b4::transport::NO_REPLY) return;  // not an answer: the operation reports it
  pos_desc_ = d;
  pos_read_ = true;
  pos_indexed_ = d.ok && d.idx_count && (d.flags & 0x80);
  cu_gone_ = false;
  const size_t n = pos_indexed_ ? d.idx_count : 1;
  if (i >= n) return;  // a BusUser's index outside this descriptor's
  emit_([this, i, n, pct = p.error ? NAN : percent_(d, p.raw)] {
    view_.available = true;
    view_.position.resize(n, NAN);
    view_.position[i] = pct;
    cu_publish_();
  });
}

// 04/0F (spec 5.2), a safe GET, only to say whether the cover takes a target position. The positions are not
// interpreted: the GET is reversed on RB500HS and nothing tells which unit it is.
void Bust4::cu_goto_(std::function<void()> then) {
  cu_->goto_supported(cu_addr_, [this, then](const b4::roles::Goto &g) {
    if (g.error) {
      cu_failed_("go to position", g.error);
      if (g.error == b4::transport::NO_REPLY) {
        cu_busy_ = false;
        return;  // as the status and command-list reads: no reply ends the chain
      }
    } else {
      if (g.supported && !goto_logged_) {
        goto_logged_ = true;
        message_("control unit 04/0F: position support; an API client that listed before this read needs a reconnect");
      }
      emit_([this, ok = g.supported, single = g.single_leaf] {
        view_.goto_supported = ok;
        view_.goto_single = single;
        cu_publish_();
      });
    }
    then();
  }, bus_->now());
}

void Bust4::cu_seen_status(b4::link::Addr from, const b4::roles::Status &s) {
  if (cu_ && cu_found_ && from.same_node(cu_addr_) && !s.error) cu_status_(s);
}

void Bust4::cu_seen_position(b4::link::Addr from, const b4::proto::Desc &d, size_t i, const b4::roles::Position &p) {
  if (cu_ && cu_found_ && from.same_node(cu_addr_) && (cu_needs_ & NEED_POSITIONS)) pos_seen_(d, i, p);
}

// Only entities that show the register in this connection, and a value of their descriptor's size: the BusUser read
// the same unit, a value of another size is not this register's.
void Bust4::cu_seen_value(b4::link::Addr from, uint8_t dev, uint8_t reg, int index, const b4::link::Bytes &value) {
  if (!cu_ || !cu_found_ || !from.same_node(cu_addr_)) return;
  emit_([this, dev, reg, index, value, gen = gen_.load()] {
    if (gen != gen_) return;
    for (auto &t : tuned_) {
      const auto &d = t.param.desc;
      const bool indexed = d.ok && (d.flags & 0x80) && d.idx_count;
      const size_t i = index < 0 ? 0 : size_t(index);
      if (t.dev != dev || t.reg != reg || t.gen != gen || !d.ok || indexed != (index >= 0) || i >= t.param.values.size() ||
          (!value.empty() && value.size() != d.size))
        continue;
      t.param.values[i] = value;
      param_read_(t);
    }
  });
}

// After our command: once its manoeuvre ends (a stopped state, partial positions included, spec 7.1), an indexed 04/11
// is read once, since movement events carry no leaf (spec 3.5).
void Bust4::cu_watch_(uint8_t st) {
  if (!watch_) return;
  if (b4::proto::state_moving(st)) {
    watch_ = 2;
  } else if (watch_ == 2 && b4::proto::state_stopped(st)) {
    watch_ = 0;
    cu_positions_(nullptr);
  }
}

// The unit is gone after no reply: until a frame from it comes in (then the reconnect read), and its motion commands
// not sent yet are dropped. Any failure reads again on its next frame.
void Bust4::cu_failed_(const char *what, const char *error) {
  message_(std::string("control unit ") + what + ": " + error);
  if (error == b4::transport::CANCELLED) return;
  cu_retry_ = true;
  if (error != b4::transport::NO_REPLY) return;  // not sent, or interrupted: not a sign it is gone
  cu_gone_ = true;
  cu_bump_();
  watch_ = 0;
  for (auto t : std::vector<b4::transport::Ticket>(cu_sent_)) bus_->cancel(t);
  emit_([this] {
    view_.available = false;
    cu_publish_();
  });
}

void Bust4::heard_event_(b4::link::Addr from) {
  if (from.a == 0xFF || (from.e & 0x7F) == 0x7F) return;  // a broadcast or wildcard source is no node (spec 2.3)
  if (heard_n_ == 0) {
    heard_cu_ = from;
    heard_n_ = 1;
  } else if (!from.same_node(heard_cu_)) {
    heard_n_ = 2;
  }
}

void Bust4::cu_command_(uint8_t cmd, uint32_t now) {
  const char *name = b4::proto::command_name(cmd);
  const std::string what = name ? name : "command " + std::to_string(cmd);
  auto over = [this, cmd] {
    if (cmd != 0x02) cu_inflight_--;
  };
  if (!cu_found_ && cmd == 0x02 && heard_n_ == 1) {
    // Not discovered yet (stand-by, spec 9.4), but exactly one node sends state events: the Stop goes there.
    char at[8];
    snprintf(at, sizeof at, "%02X%02X", heard_cu_.a, heard_cu_.e);
    cu_->stop(heard_cu_, [this, what, at = std::string(at)](const Result &r) {
      if (r.event == Result::DONE) message_(what + ": sent to " + at + ", heard before discovery");
      else if (r.event == Result::FAILED) message_(what + ": " + r.error);
    }, now);
    return;
  }
  if (!cu_found_) {
    over();
    return message_(what + ": not sent, no control unit found");
  }
  auto ticket = std::make_shared<b4::transport::Ticket>(0);
  // Refused by the client until the unit's 04/08 list was read, or when the list lacks it (spec 3.2); the Stop always
  // goes.
  *ticket = cu_->command(cu_addr_, cmd, [this, cmd, what, over, ticket](const Result &r) {
    if (r.event != Result::DONE && r.event != Result::FAILED) return;
    cu_sent_.erase(std::remove(cu_sent_.begin(), cu_sent_.end(), *ticket), cu_sent_.end());
    if (r.event == Result::FAILED) {
      over();
      return message_(what + ": " + (r.error == b4::transport::CANCELLED ? "dropped, the control unit is gone" : r.error));
    }
    message_(what + ": sent");
    if (cmd != 0x02 && pos_indexed_ && (cu_needs_ & NEED_POSITIONS)) watch_ = 1;
    // No acknowledgement (spec 3.1): read 04/01 to check (spec 9.2).
    cu_->status(cu_addr_, [this, over](const b4::roles::Status &s) {
      if (s.error) {
        cu_failed_("status", s.error);
      } else {
        cu_status_(s);
        // nothing started; pre-flashing (spec 7.1) is the manoeuvre about to start
        if (watch_ == 1 && !b4::proto::state_moving(s.state) && s.state != 6) watch_ = 0;
      }
      over();
    }, bus_->now());
  }, now);
  if (*ticket && cmd != 0x02) cu_sent_.push_back(*ticket);
}

// ---------------- register entities (role tool)

bool Tuned::raw(uint32_t &v) const {
  const auto &d = param.desc;
  const size_t i = index < 0 ? 0 : size_t(index);
  if (!d.ok || d.size < 1 || d.size > 4 || i >= param.values.size() || param.values[i].size() != d.size) return false;
  v = b4::proto::be_value(param.values[i].data(), d.size);
  return true;
}

float Tuned::shown(uint32_t raw) const {
  const auto &d = param.desc;
  double v = raw;
  if (d.unit == 0x05 && d.size >= 1 && d.size <= 4 && (raw >> (8 * d.size - 1)) & 1)
    v -= double(uint64_t(1) << (8 * d.size));  // two's complement
  if (d.kind == b4::proto::Kind::RANGE && d.scale > 1) {
    if (d.flags & 0x10) v /= d.scale;
    else if (d.flags & 0x20) v *= d.scale;
  }
  return float(v);
}

namespace {
// Why this entity cannot show the register p describes, or nullptr; its value aside. Actions, diagnostics and text are
// the console's (spec 4.5). Reads only what codegen set on t: the bus task asks it too.
const char *unfit_desc(const Tuned &t, const b4::roles::Param &p) {
  using b4::proto::Kind;
  const auto &d = p.desc;
  if (!d.ok) return p.status ? "no descriptor, refused by the device" : "no descriptor";
  if ((d.type & 0x80) || p.menu_action || d.kind == Kind::TRIGGER) return "an action, the console's";
  if (d.kind == Kind::DIAG) return "diagnostic, the console's";
  if (d.kind == Kind::TEXT) return "text, the console's";
  const bool indexed = (d.flags & 0x80) && d.idx_count;
  if (indexed && t.index < 0) return "indexed (spec 4.4), the entity needs index:";
  if (!indexed && t.index >= 0) return "no indexes, the entity takes no index:";
  if (indexed && t.index >= d.idx_count) return "index out of the descriptor's range";
  if (d.type == 0x25 && !(d.flags & 0x10)) return "a virtual position (spec 4.5) without its 04/10 ratio";
  const bool range = d.kind == Kind::RANGE, list = d.kind == Kind::LIST;
  switch (t.fit) {
    case Fit::NUMBER:
      if (!range || d.read_only) return "not a writable range, no number";
      break;
    case Fit::SELECT:
      if (!list || d.read_only) return "not a writable list, no select";
      break;
    case Fit::SWITCH: {
      const bool two = list ? d.items.size() == 2 : range && d.max > d.min && d.max - d.min == std::max<uint32_t>(d.step, 1);
      if (d.read_only || !two) return "not exactly two values, no switch";
      break;
    }
    case Fit::SENSOR:  // a list's value is the wire value, not its text
      if (!range && !list) return "not a range or a list, no sensor";
      break;
  }
  return nullptr;
}

const char *unfit(const Tuned &t) {
  if (const char *why = unfit_desc(t, t.param)) return why;
  uint32_t v;
  if (!t.raw(v)) return t.param.status ? "value refused by the device" : "value not read";
  return nullptr;
}

std::string reg_text(uint8_t dev, uint8_t reg) {
  char b[64];
  const char *name = b4::proto::reg_name(dev, reg);
  snprintf(b, sizeof b, "%02X/%02X%s%s", dev, reg, name ? " " : "", name ? name : "");
  return b;
}

// What the descriptor says the register is (spec 4.5), for the log.
std::string desc_text(const b4::proto::Desc &d) {
  using b4::proto::Kind;
  if (!d.ok) return "no descriptor";
  const char *unit = b4::proto::unit_label(d.unit);
  char b[96];
  if (d.kind == Kind::RANGE) {
    snprintf(b, sizeof b, "%u-byte range %" PRIu32 "-%" PRIu32 " step %" PRIu32 ", unit %s", d.size, d.min, d.max,
             d.step, unit ? unit : "unknown");
  } else if (d.kind == Kind::LIST) {
    snprintf(b, sizeof b, "list of %u (%s), unit %s", unsigned(d.items.size()), d.by_index() ? "by index" : "by value",
             unit ? unit : "unknown");
  } else {
    snprintf(b, sizeof b, "type %02X unit %02X flags %02X%s", d.type, d.unit, d.flags,
             d.read_only ? ", read-only" : "");
  }
  return b;
}
}  // namespace

// Main loop: a read of the entity's register came in.
void Bust4::param_read_(Tuned &t) {
  t.unfit = unfit(t);
  // Shown as float: past 2^24 a raw value has no exact float, so neither the shown value nor a write is exact.
  if (!t.unfit && t.fit == Fit::NUMBER && t.param.desc.max > (1u << 24)) t.ro = "a range wider than a float holds: read-only";
  const std::string reg = reg_text(t.dev, t.reg), desc = desc_text(t.param.desc);
  if (t.unfit) ESP_LOGW(TAG, "%s: %s; not shown: %s", reg.c_str(), desc.c_str(), t.unfit);
  else if (t.writable() && t.ro) ESP_LOGW(TAG, "%s: %s; no writes: %s", reg.c_str(), desc.c_str(), t.ro);
  else ESP_LOGD(TAG, "%s: %s", reg.c_str(), desc.c_str());
  show_param(&t);
}

// Bus task. The menu once per connection when an entity writes (spec 4.6); a failure leaves every entity read-only.
void Bust4::cu_menu_(std::function<void()> then) {
  if (!menu_wanted_ || menu_read_ || cu_gone_) return then();
  cu_->menu(cu_addr_, [this, then](const char *error, const Bytes &m) {
    if (!error) {
      menu_ = m;
      menu_read_ = true;
    } else {
      cu_failed_("menu", error);
    }
    then();
  }, bus_->now());
}

// Bus task. The register's menu entry <flags> <register> (spec 4.6): why an entity takes no write, or nullptr. Only an
// entry the installer can set (20) takes writes, never one of the unit's actions (spec 9.1); a group (08) is a heading,
// not the register.
const char *Bust4::menu_why_(b4::roles::Param &p) const {
  if (!menu_read_) return "menu 00/10 not read: read-only";
  for (size_t i = 0; p.dev == 4 && i + 1 < menu_.size(); i += 2) {
    const uint8_t fl = menu_[i];
    if (menu_[i + 1] != p.reg || !fl || (fl & 0x08)) continue;
    p.in_menu = true;
    p.menu_action = b4::roles::menu_action(p.dev, p.reg);
    if (p.menu_action) return "a menu action (spec 9.1)";
    return fl & 0x20 ? nullptr : "not offered for editing in the menu (spec 4.6): read-only";
  }
  return "not in the menu (spec 4.6): read-only";
}

// Bus task. A value to GET once the descriptor is in: an entity of this register and index can show it (spec 4.4).
bool Bust4::wanted_(const b4::roles::Param &p, int index) const {
  for (const auto &t : tuned_)
    if (t.dev == p.dev && t.reg == p.reg && t.index == index && !unfit_desc(t, p)) return true;
  return false;
}

// The learned record goes to the first free slot (SET 0A/25 FF FF, spec 6.3): refused once learn was stopped or replaced
// after its store was asked for, even when the store reaches the bus before the stop's own cancel does.
const char *Bust4::Barrier::check(const uint8_t *f, size_t n) const {
  if (shut_) return "a control unit is on the bus";
  if (learn_ && b4::link::frame_ok(f, n)) {
    const b4::link::View v{f, n};
    if (b4::proto::is_dmp(v) && b4::proto::op(v) == b4::proto::OP_SET && b4::proto::dev(v) == 0x0A &&
        b4::proto::reg(v) == 0x25 && b4::proto::data_len(v) >= 2 && b4::proto::data(v)[0] == 0xFF &&
        b4::proto::data(v)[1] == 0xFF && learn_->store_gen_ != learn_->learn_gen_)
      return "learn was stopped: not stored";
  }
  return inner_.check(f, n);
}

const char *Bust4::WriteGate::check(const uint8_t *f, size_t n) const {
  if (b4::link::frame_ok(f, n)) {
    const b4::link::View v{f, n};
    if (b4::proto::is_dmp(v) && b4::proto::op(v) == b4::proto::OP_SET) {
      if (b4::proto::dev(v) == 0x04 && b4::proto::reg(v) == 0x0F) {
        // The cover's go_to only, and only in the shape spec 5.2 gives: a malformed 04/0F frame is refused here too
        if (!hub_.goto_wanted_) return "go to position: no cover uses it";
        if (b4::proto::off(v) != 0 || !b4::proto::goto_data_ok(b4::proto::data(v), b4::proto::data_len(v)))
          return "not the shape of a go-to-position SET (spec 5.2)";
      }
      if (hub_.cu_gone_ || hub_.write_gen_ != hub_.gen_)
        return "the control unit was lost or came back since the write was asked";
    }
  }
  return inner_.check(f, n);
}

// Each register entities show, in turn: descriptor, then the values entities can show (spec 4.4, 4.5). Sent and
// unanswered ends it: the unit is gone. Another transport failure (line busy, a Stop) skips the register, which is
// read again on the unit's next frame; its entities keep what they had. A refusal is the register's own: its entities
// show nothing and say why.
void Bust4::cu_params_(size_t i, std::function<void()> then) {
  if (i >= param_regs_.size()) return then();
  const auto r = param_regs_[i];
  cu_->read_param(
      cu_addr_, r.dev, r.reg,
      [this, i, then](const b4::roles::Param &got) {
        if (got.error) {
          cu_failed_(reg_text(got.dev, got.reg).c_str(), got.error);
          if (got.error == b4::transport::NO_REPLY || got.error == b4::transport::CANCELLED) return then();
          return cu_params_(i + 1, then);
        }
        cu_gone_ = false;
        b4::roles::Param p = got;
        const char *ro = menu_why_(p);
        if (ro) p.writable = false;
        emit_([this, p, ro, gen = gen_.load()] {
          view_.available = true;
          for (auto &t : tuned_)
            if (t.dev == p.dev && t.reg == p.reg) {
              t.param = p;
              t.gen = gen;
              t.ro = ro;
              param_read_(t);
            }
          cu_publish_();
        });
        cu_params_(i + 1, then);
      },
      bus_->now(), [this](const b4::roles::Param &p, int index) { return wanted_(p, index); });
}

void Bust4::write_param(Tuned *t, uint32_t raw) {
  const std::string what = reg_text(t->dev, t->reg);
  const char *why = !cu_                               ? "role tool only"
                    : !view_.available                 ? "the control unit is gone"
                    : !view_.listed                    ? "command list not read yet"
                    : t->gen != gen_                   ? "not read again since the control unit came back"
                    : t->unfit                         ? t->unfit
                    : t->ro                            ? t->ro
                    : writing_ || editing_ || learns_ > 0 ? "busy"  // one write at a time, receiver writes included
                    : user_cu_                         ? "busy, the Gate Console is using the control unit"
                                                       : nullptr;
  if (why) message_(what + ": " + why);
  else
    writing_ = post_([this, t, p = t->param, raw, what, gen = t->gen](uint32_t now) { param_write_(t, p, raw, what, gen, now); },
                     true, "write", true, false, true);
  if (why || !writing_) show_param(t);  // refused: the entity shows what it holds
}

// Bus task. Only in the connection it was asked in (WriteGate checks again when the frame leaves). One SET, validated
// against the descriptor first, never repeated, then the written index read back (spec 4.3, 4.4).
void Bust4::param_write_(Tuned *t, const b4::roles::Param &p, uint32_t raw, const std::string &what, uint32_t gen,
                         uint32_t now) {
  if (gen != gen_ || cu_gone_) {
    message_(what + ": not sent, the control unit was lost or came back");
    return emit_([this, t] {
      writing_ = false;
      show_param(t);
    });
  }
  write_gen_ = gen;
  cu_->write_param(cu_addr_, p, t->index, raw, false, [this, t, p, what](const b4::roles::WriteResult &w) {
    // Sent and its read-back unanswered: the unit is gone. Any other value not read back: read again on its next frame.
    if (w.read_error == b4::transport::NO_REPLY) cu_failed_(what.c_str(), b4::transport::NO_REPLY);
    else if (w.sent && !w.read_back) cu_retry_ = true;
    std::string text = what + ": " + (!w.error ? "set" : w.sent ? w.error : std::string("not sent, ") + w.error);
    if (w.read_back) text += ", reads " + b4::proto::format_value(p.desc, w.value_after.data(), w.value_after.size());
    else if (w.sent) text += ", not read back";
    message_(text);
    emit_([this, t, w] {
      writing_ = false;
      const size_t i = t->index < 0 ? 0 : size_t(t->index);
      for (auto &u : tuned_) {
        if (u.dev != t->dev || u.reg != t->reg) continue;
        if (i < u.param.values.size() && w.read_back) u.param.values[i] = w.value_after;
        else if (i < u.param.values.size() && w.sent) u.param.values[i].clear();  // what the unit holds is not known
        param_read_(u);
      }
    });
  }, now);
}

void Bust4::read_parameters() {
  if (!cu_ || tuned_.empty()) return message_("read parameters: no register entity");
  post_(
      [this](uint32_t) {
        if (!cu_found_) return message_("read parameters: no control unit found");
        if (cu_busy_) return message_("read parameters: a read runs already");
        cu_busy_ = true;
        cu_menu_([this] {
          if (cu_gone_) {
            cu_busy_ = false;
            return;
          }
          cu_params_(0, [this] { cu_busy_ = false; });
        });
      },
      true, "read parameters", true, false, true);
}

}  // namespace esphome::bust4
