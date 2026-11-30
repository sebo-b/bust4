// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// What the control-unit pages read (cu.cpp), and their job. Internal to the console module.
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "bust4/console/console.h"

namespace bust4::console {

// One per node: the control unit's (Console::cs_), and another node's menu (Console::devs_), which uses the menu, job
// and identity fields only (identity: its product, hardware and firmware for a node that is no control unit).
struct Console::CuState {
  Addr node{};
  uint8_t type{4};  // the node's profile (00/04 WHO, spec 5.1): 04 a control unit
  uint8_t dev{4};   // the device the menu's entries are registers of: the profile, 00 for an information menu (spec 6.1)
  uint32_t seen{0};  // another node's Heard::seen when this was started: a change makes what was read stale
  bool known{false};  // the data below is from node, read in the host's connection gen
  uint32_t gen{0};
  roles::Identity id;
  bool id_read{false};
  roles::Status st;
  bool st_read{false};
  proto::StateEvent ev;
  bool ev_seen{false};
  proto::MovementEvent mv;
  bool mv_seen{false};
  roles::Positions pos;
  bool pos_read{false};
  bool goto_read{false}, goto_ok{false}, goto_single{false};  // 04/0F (spec 5.2)
  link::Bytes goto_raw;  // its GET as received, shown raw: the scale is reversed on some units
  uint32_t id_at{0}, st_at{0}, ev_at{0}, mv_at{0}, pos_at{0};
  uint32_t ev_n{0};  // state events heard: the page reads again after each new one
  // The last state event with a fault code (spec 7.3), or a search failure, error or warning state (spec 7.1)
  proto::StateEvent fault;
  bool fault_seen{false};
  uint32_t fault_at{0};
  // The menu (spec 4.6): its register entries in menu order, grouped into sections by its group headings
  bool menu_read{false};
  uint32_t menu_at{0}, menus{0};  // menus: menus read since start, so a page sees that its entry numbers changed
  struct Entry {
    uint8_t flags, reg;
    size_t section;
    bool read;
    roles::Param p;
  };
  std::vector<Entry> entries;
  struct Section {
    uint8_t head;  // the group heading's register, 0 before the first heading
    std::string title;
    std::vector<std::pair<uint8_t, std::string>> parts;  // each heading above it with its register, for the UI's tables
    size_t first, count;
  };
  std::vector<Section> sections;
  std::map<uint8_t, roles::Param> diag;  // 04/DA, D0, D1, D2 as last read (spec 8.2-8.5)
  std::map<uint8_t, uint32_t> diag_at;
  struct Job {
    bool dump{false}, all{false}, running{true}, cancelled{false};  // all: every entry's value, no section
    int section{-1};
    enum Step : uint8_t { IDENTITY, MENU, ENTRIES, STATUS, DIAG, OVER } step{ENTRIES};
    size_t next{0}, end{0}, done{0}, failed{0}, diag{0};
    uint32_t gen{0};  // the host's connection count when it started: what it reads belongs to it
    const char *code{nullptr};
    std::string error;
    std::vector<std::string> failures;  // the dump's reads that failed, besides the registers: its header lists them
    roles::OpId op{roles::OpId::NONE};
  };
  std::shared_ptr<Job> job;
  std::shared_ptr<const Job> dump;  // the last dump job: the dump text says whether it completed, after later jobs too
};

}  // namespace bust4::console
