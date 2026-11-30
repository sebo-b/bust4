// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
#include "esphome/core/automation.h"
#include "bust4.h"
#include "remotes_select.h"

namespace esphome::bust4 {

template<typename... Ts> class ReadRemotesAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  void play(const Ts &...x) override { this->parent_->read_remotes(); }
};

template<typename... Ts> class LearnAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(int32_t, command)  // range-checked by learn() before any narrowing
  TEMPLATABLE_VALUE(uint32_t, duration)
  void play(const Ts &...x) override { this->parent_->learn(this->command_.value(x...), this->duration_.value(x...)); }
};

template<typename... Ts> class ReadParametersAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  void play(const Ts &...x) override { this->parent_->read_parameters(); }
};

template<typename... Ts> class LearnStopAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  void play(const Ts &...x) override { this->parent_->learn_stop(); }
};

// The slot from slot:, or the row selected in remote:. A select of another hub is refused: its rows are not this hub's
// receiver.
template<typename... Ts> class SlotAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(int, slot)
#ifdef USE_SELECT
  void set_remote(RemotesSelect *s) { remote_ = s; }
#endif

 protected:
  // serial: the selected row's remote, checked on the slot before the write; -1 for a slot given by number.
  bool slot_of_(int &slot, std::string &label, int32_t &serial, const char *what, const Ts &...x) {
    serial = -1;
#ifdef USE_SELECT
    if (remote_) {
      if (remote_->get_parent() != this->parent_) {
        this->parent_->message_(std::string(what) + ": the remote select belongs to another bust4 hub");
        return false;
      }
      label = remote_->selected_label();
      slot = remote_->selected_slot();
      if (const RemoteSlot *r = remote_->selected()) serial = int32_t(r->remote.serial);
      return true;
    }
#endif
    slot = this->slot_.value(x...);
    return true;
  }
#ifdef USE_SELECT
  RemotesSelect *remote_{nullptr};
#endif
};

template<typename... Ts> class RemoveRemoteAction : public SlotAction<Ts...> {
 public:
  void play(const Ts &...x) override {
    std::string label;
    int slot;
    int32_t serial;
    if (this->slot_of_(slot, label, serial, "remove", x...)) this->parent_->remove_remote(slot, label, serial);
  }
};

template<typename... Ts> class SetRemoteEnabledAction : public SlotAction<Ts...> {
 public:
  TEMPLATABLE_VALUE(bool, enabled)  // not set: toggle
  void play(const Ts &...x) override {
    std::string label;
    int slot;
    int32_t serial;
    if (this->slot_of_(slot, label, serial, "disable", x...))
      this->parent_->set_remote_enabled(slot, this->enabled_.has_value() ? int(this->enabled_.value(x...)) : -1, label,
                                        serial);
  }
};

template<typename... Ts> class SetStateAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(uint8_t, state)
  void play(const Ts &...x) override { this->parent_->set_state(this->state_.value(x...)); }
};

template<typename... Ts> class SimulateKeyAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(uint8_t, value)
  TEMPLATABLE_VALUE(bool, mode2)
  TEMPLATABLE_VALUE(uint32_t, hold_ms)
  void play(const Ts &...x) override {
    this->parent_->simulate_key(this->value_.value(x...), this->mode2_.value(x...), this->hold_ms_.value(x...));
  }
};

template<typename... Ts> class SimulateControlUnitAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(bool, present)
  TEMPLATABLE_VALUE(bool, after_status)
  void play(const Ts &...x) override {
    this->parent_->simulate_control_unit(this->present_.value(x...), this->after_status_.value(x...));
  }
};

template<typename... Ts> class SimulateReceiverAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(bool, refuse_config_writes)
  TEMPLATABLE_VALUE(bool, apply_refused)
  TEMPLATABLE_VALUE(uint32_t, silent_ms)
  TEMPLATABLE_VALUE(int, set_budget)
  void play(const Ts &...x) override {
    this->parent_->simulate_receiver(this->refuse_config_writes_.value(x...), this->apply_refused_.value(x...),
                                     this->silent_ms_.value(x...), this->set_budget_.value(x...));
  }
};

template<typename... Ts> class SimulateRemoteAction : public Action<Ts...>, public Parented<Bust4> {
 public:
  TEMPLATABLE_VALUE(uint32_t, serial)
  void play(const Ts &...x) override { this->parent_->simulate_remote(this->serial_.value(x...)); }
};

}  // namespace esphome::bust4
