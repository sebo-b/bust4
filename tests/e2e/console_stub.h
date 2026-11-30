// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Test only (tests/e2e/oxilr_host_sim.py): stands in for the Gate Console as the hub's BusUser, with a receiver client
// of its own that reads slots 100-199 on request, so the hub's half of the receiver exclusion runs on the host. It
// counts the hub's frames to the receiver that go out while it holds the receiver (none may), and the hub's reads of
// slot 0 (a list read starts there). The same for the control unit (tests/e2e/gate_host_sim.py): a client of its own
// that reads 04/03 25 times on request, the hub's frames to device 04 meanwhile counted, and afterwards a value of 04/81
// handed to the hub as the console hands what it read.
#include <atomic>
#include <memory>
#include "esphome/components/bust4/bust4.h"
#include <bust4/link/frame.h>
#include <bust4/proto/dmp.h>
#include <bust4/roles/cu.h>
#include <bust4/roles/oxi.h>

class ConsoleStub : public esphome::bust4::BusUser {
 public:
  explicit ConsoleStub(esphome::bust4::Bust4 *hub) : hub_(hub) {}
  std::atomic<bool> hold{false}, busy{false};
  std::atomic<int> interleaved{0}, slot0_reads{0};
  std::atomic<bool> cu_hold{false}, cu_held{false};
  std::atomic<int> cu_interleaved{0};

  void bus_tap(char dir, const uint8_t *f, size_t n, uint32_t now) override {
    if (oxi_) oxi_->tap(dir, f, n, now);
    if (dir != '>' || !::bust4::link::frame_ok(f, n)) return;
    const ::bust4::link::View v{f, n};
    if (holding_cu_ && ::bust4::proto::is_dmp(v) && ::bust4::proto::dev(v) == 0x04 && ::bust4::proto::reg(v) != 0x03)
      cu_interleaved++;  // ours are all 04/03
    if (!::bust4::proto::is_dmp(v) || ::bust4::proto::dev(v) != 0x0A) return;
    const bool slot_read = ::bust4::proto::reg(v) == 0x25 && ::bust4::proto::op(v) == ::bust4::proto::OP_GET &&
                           ::bust4::proto::data_len(v) >= 2;
    const int slot = slot_read ? ::bust4::proto::data(v)[0] << 8 | ::bust4::proto::data(v)[1] : -1;
    if (slot == 0) slot0_reads++;
    if (holding_ && slot < 100) interleaved++;  // ours are 100 and up
  }
  void bus_step(uint32_t now) override {
    if (hold.exchange(false) && (!oxi_ || oxi_->idle())) {
      if (!oxi_)
        oxi_ = std::make_unique<::bust4::roles::OxiClient>(this->hub_->bus(), this->hub_->receiver_address(),
                                                         ::bust4::roles::read_only());
      holding_ = true;
      busy = true;
      oxi_->read_slots(100, 199, nullptr, [this](const ::bust4::roles::SlotScan &) {
        holding_ = false;
        busy = false;
        this->hub_->receiver_changed();  // as the console after a memory write
      }, now);
    }
    if (oxi_) oxi_->tick(now);
    ::bust4::link::Addr a;
    if (cu_hold.exchange(false) && this->hub_->control_unit_address(a) && (!cu_ || cu_->idle())) {
      if (!cu_) cu_ = std::make_unique<::bust4::roles::CuClient>(this->hub_->bus(), ::bust4::roles::read_only());
      holding_cu_ = true;
      cu_held = true;
      for (int i = 0; i < 25; i++)
        cu_->read_param(a, 4, 0x03, [this, a, i](const ::bust4::roles::Param &) {
          if (i < 24) return;
          holding_cu_ = false;
          cu_held = false;
          this->hub_->cu_seen_value(a, 4, 0x81, -1, {0x2A});  // as the console after a read
        }, now);
    }
  }
  bool bus_cu_busy() const override { return cu_ && !cu_->idle(); }
  bool bus_receiver_busy() const override { return oxi_ && !oxi_->idle(); }

 private:
  esphome::bust4::Bust4 *hub_;
  std::unique_ptr<::bust4::roles::OxiClient> oxi_;
  bool holding_{false}, holding_cu_{false};
  std::unique_ptr<::bust4::roles::CuClient> cu_;
};

inline ConsoleStub *console_stub = nullptr;
