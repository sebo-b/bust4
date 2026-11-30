// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
#include "esphome/core/defines.h"
#ifdef USE_SELECT
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "esphome/components/select/select.h"
#include "bust4.h"

namespace esphome::bust4 {

// The receiver's remote list as options: one row per record, "SERIAL [function]", ", disabled" for a disabled record,
// " s<slot>" only where two rows would read the same; sorted, so a remote's rows group. Rebuilt after each list read;
// the selected row stays selected by slot.
class RemotesSelect : public select::Select, public Component, public Parented<Bust4> {
 public:
  void setup() override;
  // Registers the list listener and the namer with the hub; called from codegen, before any component's setup.
  void hook();
  void add_function_name(uint8_t cmd, const char *name) { names_[cmd] = name; }
  void set_mode1_name(const char *name) { mode1_ = name; }
  // The selected row, or nullptr ("none").
  const RemoteSlot *selected() const;
  int selected_slot() const { return selected() ? selected()->slot : -1; }
  std::string selected_label() const;
  std::string function_name(const ::bust4::proto::Remote &r) const;

 protected:
  void control(size_t index) override { this->publish_state(index); }
  void update_(const std::vector<RemoteSlot> &list);
  std::string label_of_(int slot) const;

  std::map<uint8_t, std::string> names_;
  std::string mode1_{"Mode I"};
  std::vector<RemoteSlot> rows_;     // in option order
  // The options (set_options_static: ESPHome neither copies nor frees them) and the strings they point into, newest
  // last. web_server reads them on its HTTP task while the list updates on the main loop: the previous generation
  // stays one list update (a whole receiver scan, seconds apart) after it is replaced. That narrows the race, it does
  // not close it: ESPHome publishes the options' pointer and size as two separate writes, as for any select whose
  // options change at run time.
  static constexpr size_t KEEP = 2;
  struct Options {
    std::vector<std::string> labels;
    std::vector<const char *> ptrs;
  };
  std::deque<Options> gens_{1};
  const std::vector<std::string> &labels_() const { return this->gens_.back().labels; }
};

}  // namespace esphome::bust4
#endif
