// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Control-unit entities (role tool). Each one follows the hub's CuView on the main loop; while the control unit is gone
// they show no state ("unavailable" for a text; a cover keeps its last one). Names come from the spec tables (spec 3.2,
// 7.1, 7.3). Each declares what it needs read at boot (CuNeed).
#include <cinttypes>
#include <cmath>
#include <limits>
#include <string>
#include <vector>
#include "esphome/core/controller_registry.h"
#include "esphome/core/defines.h"
#include "esphome/core/log.h"
#include "bust4.h"
#include <bust4/proto/desc.h>
#include <bust4/proto/names.h>
#ifdef USE_COVER
#include "esphome/components/cover/cover.h"
#endif
#ifdef USE_BUTTON
#include "esphome/components/button/button.h"
#endif
#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_NUMBER
#include "esphome/components/number/number.h"
#endif
#ifdef USE_SELECT
#include "esphome/components/select/select.h"
#endif
#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif

namespace esphome::bust4 {

#ifdef USE_COVER
// Open, close and stop as run commands 03, 04 and the exact Stop 02 (spec 3.1, 3.2), sent as asked: the control unit
// decides. Where the unit answers 04/0F with 6 bytes (spec 5.2, untested on hardware: no such unit was available) the
// cover also takes a target position: one SET per call, leaf 1 and leaf 2 the same target, or FFFF on a one-leaf unit. The state comes from the unit's state
// (spec 7.1): Open and Closed are the endpoints, a moving gate is not closed, any other state keeps what was shown.
// Intermediate positions are not reported: the spec gives no position scale common to 04/11 and 04/0F. Nothing is
// published before the first state or while the unit is gone.
class Bust4Cover : public cover::Cover, public Component, public Parented<Bust4> {
 public:
  void hook() {
    this->parent_->add_cu_listener([this](const CuView &v) { this->update_(v); }, NEED_STATUS | NEED_GOTO);
  }
  cover::CoverTraits get_traits() override {
    cover::CoverTraits t;
    t.set_supports_stop(true);
    // spec 5.2: the unit's GET 04/0F answered. The API sends an entity's traits when a client lists it, so a client that
    // lists before the boot read answered sees no position; a later list (a reconnect) shows it.
    t.set_supports_position(this->parent_->cu_view().goto_supported);
    return t;
  }

 protected:
  void control(const cover::CoverCall &call) override {
    if (call.get_stop()) return this->parent_->command(0x02);
    const auto &pos = call.get_position();
    if (!pos.has_value()) return;
    if (*pos == cover::COVER_OPEN) return this->parent_->command(0x03);
    if (*pos == cover::COVER_CLOSED) return this->parent_->command(0x04);
    const CuView &v = this->parent_->cu_view();
    if (!v.goto_supported) return ESP_LOGW("bust4", "cover: open, close and stop only");
    // Tenths of a percent of the leaf's learned travel (spec 5.2); one leaf takes FFFF for the second
    const uint32_t target = uint32_t(std::lround(*pos * 1000.0f));
    this->parent_->go_to(target, v.goto_single ? 0xFFFF : target);
  }
  void update_(const CuView &v) {
    const int s = v.state;
    if (!v.available || s < 0) return;
    this->current_operation = s == 2   ? cover::COVER_OPERATION_OPENING
                              : s == 3 ? cover::COVER_OPERATION_CLOSING
                                       : cover::COVER_OPERATION_IDLE;
    if (s == 5) this->position = cover::COVER_CLOSED;
    else if (s == 4 || s == 2 || s == 3) this->position = cover::COVER_OPEN;
    this->publish_state(false);
  }
};
#endif

#ifdef USE_BUTTON
class Bust4Button : public button::Button, public Parented<Bust4> {
 public:
  void set_command(uint8_t cmd) { cmd_ = cmd; }

 protected:
  void press_action() override { this->parent_->command(cmd_); }
  uint8_t cmd_{0};
};
#endif

#ifdef USE_SENSOR
// % of 04/11's descriptor range at this index (spec 4.4, 4.5), not of the gate's travel; NaN while unknown or gone.
inline void position_sensor(Bust4 *hub, sensor::Sensor *s, uint8_t index) {
  hub->add_cu_listener([s, index](const CuView &v) {
    const float p = v.available && index < v.position.size() ? v.position[index] : NAN;
    const float was = s->get_raw_state();
    if (!s->has_state() || (p != was && !(std::isnan(p) && std::isnan(was)))) s->publish_state(p);
  }, NEED_POSITIONS);
}
#endif

#ifdef USE_TEXT_SENSOR
// The state (spec 3.4, 7.1) or the last manoeuvre result, 04/01 byte 2 (spec 8.1, 7.3).
inline void cu_text_sensor(Bust4 *hub, text_sensor::TextSensor *t, bool last) {
  hub->add_cu_listener([t, last](const CuView &v) {
    const int code = last ? v.last : v.state;
    const char *name = code < 0 ? "unknown" : last ? ::bust4::proto::flash_name(code) : ::bust4::proto::state_name(code);
    const std::string text = !v.available ? "unavailable" : name ? name : std::to_string(code);
    if (!t->has_state() || t->state != text) t->publish_state(text);
  }, NEED_STATUS);
}
#endif

#ifdef USE_BINARY_SENSOR
// Opening or closing (spec 7.1), from state and movement events and 04/01.
inline void moving_sensor(Bust4 *hub, binary_sensor::BinarySensor *b) {
  hub->add_cu_listener([b](const CuView &v) {
    if (!v.available) return b->invalidate_state();
    if (v.state >= 0) b->publish_state(::bust4::proto::state_moving(v.state));
  }, NEED_STATUS);
}
#endif

// Register entities: a control-unit register as its descriptor describes it (spec 4.5). Each shows what was read from
// the unit, nothing assumed or restored; a write shows the value read back after it. While the unit is gone, before
// the register was read again after a reconnect, or when it does not fit, an entity shows no state. A select's options
// and a switch's two values are the first descriptor's of the boot: a later descriptor that differs leaves the entity
// without a state until a restart, so option storage is never replaced while something may read it.
// Changes made elsewhere show after a reconnect or bust4.read_parameters.

#ifdef USE_NUMBER
// A range (spec 4.5): minimum, maximum and step from the descriptor, scaled as it says.
class Bust4Number : public number::Number, public Parented<Bust4> {
 public:
  void hook(uint8_t dev, uint8_t reg, int index, Fit fit) {
    t_ = this->parent_->add_param(dev, reg, index, fit, [this](const Tuned &t, bool on) { this->update_(t, on); });
  }

 protected:
  void control(float value) override {
    // Only a value one raw value shows exactly (spec 4.5): finite, in the raw range, scaling back to what was asked.
    const double raw = value / this->t_->shown(1), r = std::round(raw);
    if (!std::isfinite(raw) || r < 0 || r > 4294967295.0 ||
        std::fabs(this->t_->shown(uint32_t(r)) - value) >
            std::numeric_limits<float>::epsilon() * std::max(1.0f, std::fabs(value))) {
      ESP_LOGW("bust4", "%02X/%02X: %g is not a value of the register", this->t_->dev, this->t_->reg, value);
      return this->parent_->show_param(this->t_);
    }
    this->parent_->write_param(this->t_, uint32_t(r));
  }
  void update_(const Tuned &t, bool on) {
    uint32_t v;
    if (!on || t.unfit || !t.raw(v)) {
      if (!this->has_state() || !std::isnan(this->state)) this->publish_state(NAN);
      return;
    }
    const auto &d = t.param.desc;
    this->traits.set_min_value(t.shown(d.min));
    this->traits.set_max_value(t.shown(d.max));
    this->traits.set_step(t.shown(std::max<uint32_t>(d.step, 1)));
    this->publish_state(t.shown(v));
  }
  Tuned *t_{nullptr};
};
#endif

#ifdef USE_SENSOR
// A range's value scaled as the descriptor says, or a list's wire value (spec 4.5).
class Bust4ParamSensor : public sensor::Sensor, public Parented<Bust4> {
 public:
  void hook(uint8_t dev, uint8_t reg, int index, Fit fit) {
    this->parent_->add_param(dev, reg, index, fit, [this](const Tuned &t, bool on) {
      uint32_t v;
      const float s = on && !t.unfit && t.raw(v) ? t.shown(v) : NAN, was = this->get_raw_state();
      if (!this->has_state() || !(s == was || (std::isnan(s) && std::isnan(was)))) this->publish_state(s);
    });
  }
};
#endif

#ifdef USE_SELECT
// A list (spec 4.5): the options are its items, by the unit's own text or the spec's names; the wire value is the item
// (a list by value) or its position (by index).
class Bust4ParamSelect : public select::Select, public Parented<Bust4> {
 public:
  void hook(uint8_t dev, uint8_t reg, int index, Fit fit) {
    t_ = this->parent_->add_param(dev, reg, index, fit, [this](const Tuned &t, bool on) { this->update_(t, on); });
  }

 protected:
  void control(size_t index) override {
    if (this->changed_ || index >= this->items_.size()) return this->parent_->show_param(this->t_);
    this->parent_->write_param(this->t_, this->by_index_ ? uint32_t(index) : this->items_[index]);
  }
  void update_(const Tuned &t, bool on) {
    uint32_t v;
    if (!on || t.unfit || !t.raw(v)) return this->clear_();
    const auto &d = t.param.desc;
    std::vector<std::string> labels;
    for (size_t i = 0; i < d.items.size(); i++) labels.push_back(::bust4::proto::list_text(d, i));
    if (!this->fixed_) {
      this->fixed_ = true;
      this->labels_ = std::move(labels);
      this->items_ = d.items;
      this->by_index_ = d.by_index();
      FixedVector<const char *> opts;
      opts.init(this->labels_.size());
      for (const auto &l : this->labels_) opts.push_back(l.c_str());
      this->traits.set_options(opts);
    } else if (!this->changed_ && (labels != this->labels_ || d.items != this->items_ || d.by_index() != this->by_index_)) {
      this->changed_ = true;
      ESP_LOGW("bust4", "%02X/%02X: descriptor changed: restart", t.dev, t.reg);
    }
    if (this->changed_) return this->clear_();
    for (size_t i = 0; i < this->items_.size(); i++)
      if (this->by_index_ ? v == i : v == this->items_[i]) return this->publish_state(i);
    ESP_LOGW("bust4", "%02X/%02X: value 0x%02" PRIX32 " is not in the register's list", t.dev, t.reg, v);
    this->clear_();
  }
  void clear_() {
    if (!this->has_state()) return;
    this->set_has_state(false);
#ifdef USE_CONTROLLER_REGISTRY
    ControllerRegistry::notify_select_update(this);
#endif
  }
  Tuned *t_{nullptr};
  bool fixed_{false}, changed_{false}, by_index_{false};
  std::vector<std::string> labels_;  // the options' storage: set once
  ::bust4::link::Bytes items_;
};
#endif

#ifdef USE_SWITCH
// Exactly two values (spec 4.5): off is a range's minimum or a list's first item, on its maximum or second item.
class Bust4ParamSwitch : public switch_::Switch, public Parented<Bust4> {
 public:
  void hook(uint8_t dev, uint8_t reg, int index, Fit fit) {
    t_ = this->parent_->add_param(dev, reg, index, fit, [this](const Tuned &t, bool on) { this->update_(t, on); });
  }

 protected:
  void write_state(bool state) override {
    if (!this->fixed_ || this->changed_) return this->parent_->show_param(this->t_);
    this->parent_->write_param(this->t_, state ? this->on_ : this->off_);
  }
  void update_(const Tuned &t, bool on) {
    uint32_t v;
    if (!on || t.unfit || !t.raw(v)) return this->clear_();
    const auto &d = t.param.desc;
    const bool list = d.kind == ::bust4::proto::Kind::LIST;  // two items: unfit says so
    const uint32_t off = list ? (d.by_index() ? 0 : d.items[0]) : d.min, onv = list ? (d.by_index() ? 1 : d.items[1]) : d.max;
    if (!this->fixed_) {
      this->fixed_ = true;
      this->off_ = off;
      this->on_ = onv;
    } else if (!this->changed_ && (off != this->off_ || onv != this->on_)) {
      this->changed_ = true;
      ESP_LOGW("bust4", "%02X/%02X: descriptor changed: restart", t.dev, t.reg);
    }
    if (this->changed_) return this->clear_();
    if (v == this->on_ || v == this->off_) return this->publish_state(v == this->on_);
    ESP_LOGW("bust4", "%02X/%02X: value %" PRIu32 " is neither of the register's two", t.dev, t.reg, v);
    this->clear_();
  }
  void clear_() {
    if (!this->has_state()) return;
    this->set_has_state(false);
    this->publish_dedup_ = {};  // the next value is published, even the one shown before
#ifdef USE_CONTROLLER_REGISTRY
    ControllerRegistry::notify_switch_update(this);
#endif
  }
  Tuned *t_{nullptr};
  bool fixed_{false}, changed_{false};
  uint32_t off_{0}, on_{0};
};
#endif

}  // namespace esphome::bust4
