// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "remotes_select.h"
#ifdef USE_SELECT
#include <algorithm>
#include <cstdio>
#include <numeric>

namespace esphome::bust4 {

void RemotesSelect::hook() {
  this->parent_->add_remotes_listener([this](const std::vector<RemoteSlot> &l) { this->update_(l); });
  this->parent_->set_namer([this](int slot) { return this->label_of_(slot); },
                           [this](const ::bust4::proto::Remote &r) { return this->function_name(r); });
}

void RemotesSelect::setup() {
  if (rows_.empty()) this->publish_state(size_t(0));  // "none" until the list is read
}

std::string RemotesSelect::function_name(const ::bust4::proto::Remote &r) const {
  if (!r.cmd && !r.key) return mode1_;  // Mode I: the whole remote (spec 6.3)
  auto it = names_.find(r.cmd);
  return it != names_.end() ? it->second : "cmd " + std::to_string(r.cmd);
}

const RemoteSlot *RemotesSelect::selected() const {
  auto i = this->active_index();
  return i.has_value() && *i < rows_.size() ? &rows_[*i] : nullptr;
}

std::string RemotesSelect::selected_label() const {
  auto i = this->active_index();
  return i.has_value() && *i < rows_.size() ? labels_()[*i] : "";
}

std::string RemotesSelect::label_of_(int slot) const {
  for (size_t i = 0; i < rows_.size(); i++)
    if (rows_[i].slot == slot) return labels_()[i];
  return "";
}

void RemotesSelect::update_(const std::vector<RemoteSlot> &list) {
  const int keep = this->selected_slot();
  std::vector<std::string> labels;
  for (const auto &r : list) {
    char b[64];
    snprintf(b, sizeof b, "%06X [%s%s]", unsigned(r.remote.serial & 0x7FFFFF), this->function_name(r.remote).c_str(),
             r.disabled() ? ", disabled" : "");
    std::string label = b;
    if (std::find(labels.begin(), labels.end(), label) != labels.end()) label += " s" + std::to_string(r.slot);
    labels.push_back(label);
  }
  std::vector<size_t> order(list.size());
  std::iota(order.begin(), order.end(), 0);
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return labels[a] < labels[b]; });
  rows_.clear();
  Options &g = this->gens_.emplace_back();  // a deque: the older generations stay where they are
  g.labels.reserve(order.size());
  for (size_t i : order) {
    rows_.push_back(list[i]);
    g.labels.push_back(labels[i]);
  }
  if (g.labels.empty()) g.ptrs.push_back("none");
  for (const auto &l : g.labels) g.ptrs.push_back(l.c_str());
  this->traits.set_options_static(g.ptrs.data(), g.ptrs.size());
  while (this->gens_.size() > KEEP) this->gens_.pop_front();
  size_t sel = 0;
  for (size_t i = 0; i < rows_.size(); i++)
    if (rows_[i].slot == keep) sel = i;
  this->publish_state(sel);
}

}  // namespace esphome::bust4
#endif
