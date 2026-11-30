// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Control-unit client: discovery, identity, status, run commands, state and movement events, parameters through
// their descriptors (spec chapters 3 and 4, 8.1). Single-threaded on a Bus; every operation reports through its
// callback, one operation at a time (commands and Stop skip that queue).
// Destroying the client withdraws its request on the bus; do not destroy it from inside one of its own callbacks.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "bust4/proto/dep.h"
#include "bust4/proto/desc.h"
#include "bust4/roles/ops.h"

namespace bust4::roles {

using link::Addr;
using link::Bytes;

// Failure reasons of this client, besides the transport's and REFUSED (ops.h). Compare by pointer.
extern const char *const NOT_LISTED;   // the command is not in the device's 04/08 list (spec 3.2)
extern const char *const NO_LIST;      // the device's 04/08 list is not known: only the exact Stop goes
extern const char *const NOT_UNICAST;  // a broadcast or wildcard destination (spec 2.3)
extern const char *const WRONG_NODE;   // a write to another node than the one the parameter was read from
extern const char *const NOT_WRITABLE;   // the menu does not offer it for editing, or its descriptor is read-only
extern const char *const BAD_INDEX;    // index missing, or not below the descriptor's index count (spec 4.4)
extern const char *const GOTO_UNSUPPORTED;  // the node did not answer 04/0F with 6 bytes: go_to sends nothing (spec 5.2)
extern const char *const GOTO_TARGET;       // leaf 1 0-1000, leaf 2 0-1000 or FFFF, FFFF on a single-leaf unit (spec 5.2)
extern const char *const BAD_INFO;          // an INFO reply that is no descriptor: too short, or its index count missing (spec 4.5)
extern const char *const STOPPED;           // a Stop came between the go_to request and its turn: nothing sent

struct Found {
  Addr addr;
  uint8_t type{0};  // WHO reply: 04 control unit, 0A receiver (spec 5.1)
};
struct Discovery {
  const char *error{nullptr};
  std::vector<Found> nodes;
};

struct Identity {
  const char *error{nullptr};
  std::string maker, product, hw, fw, description, product_code, mac;  // 00/08 09 0A 0B 0C 20 as text, 00/07 as hex
  uint8_t automation_type{0};  // 04/00 (spec 5.2), 0 if not read
  Bytes commands;              // 04/08 INFO list (spec 4.5); empty if not read
  uint32_t ratio{0};           // 04/10 (spec 4.5, type 25), 0 if not read
};

// 04/01, spec 8.1. A field past the end of raw was not sent: it reads 0 here, so check raw.size().
struct Status {
  const char *error{nullptr};
  Bytes raw;
  uint8_t state{0}, flags{0}, last{0}, advanced{0};  // bytes 0-3: state, flags, last manoeuvre result, advanced diagnostic
  bool battery{false}, builtin_radio{false}, modular{false};  // flags bits 5, 6, 7: clear = yes, on every product
  // Bits 0-4 differ per product: proto::classify_product names the unit from its identity strings (spec 5.1), and
  // proto::ho7124_status_flags reads these bits when that says HO7124 (either firmware row, spec 8.1).
  bool has_modules{false};  // a modular unit's bytes 4-6
  uint8_t installed{0}, in_error{0}, in_boot{0};
};

// One value of 04/11 (spec 4.5). error: why this index has none (no reply, refused, another size than the descriptor's).
struct Position {
  const char *error{nullptr};
  uint32_t raw{0};
  std::string text;
};
struct Positions {
  const char *error{nullptr};  // NO_REPLY if a read got no reply, CANCELLED
  proto::Desc desc;            // 04/11's descriptor; not ok if the unit gave none
  std::vector<Position> values;  // one per index (spec 4.4), in index order: a failed index keeps its place
};

// A GET of 04/0F (spec 5.2): safe. supported: status 00 and exactly 6 bytes; single_leaf: bytes 4-5 are FFFF. value is
// the reply as received, never interpreted here (the GET is reversed on RB500HS and nothing tells which unit it is).
struct Goto {
  const char *error{nullptr};  // the read's transport error, if it got no answer
  bool supported{false}, single_leaf{false};
  Bytes value;
};
// One SET of 04/0F. moved: after an ack 00, a state event (opening, closing or pre-flashing, spec 3.4, 7.1) or a
// movement event (spec 3.5) from the unit within a short window; a status of 00 alone does not mean the gate moves
// (spec 5.2). Untested on hardware: no unit with this register was available.
struct GotoResult {
  const char *error{nullptr};  // why nothing was sent, or the SET's failure (REFUSED: status not 00)
  bool sent{false}, acked{false};
  uint8_t status{0};
  bool moved{false};
};

// The control unit's actions a menu offers: 04/0A, 0B, 0C (spec 9.1: a search, position learning, an erase). Known by
// the register: the menu's flags say who may set an entry, not what it does (spec 4.6).
bool menu_action(uint8_t dev, uint8_t reg);

struct Param {
  Addr node;  // the node it was read from; write_param writes only there
  uint8_t dev{0}, reg{0};
  std::string path;  // menu groups joined by " / "
  bool in_menu{false}, writable{false}, confirm{false}, no_read{false};
  bool menu_action{false};  // one of the unit's actions, menu_action(dev, reg)
  proto::Desc desc;  // desc.ok: read with INFO
  uint8_t status{0xFF};  // of the last read (spec 4.3); FF: no reply
  const char *error{nullptr};  // the transport's error of a read that got no answer (NO_REPLY, BUS_BUSY, INTERRUPTED, ...)
  std::vector<Bytes> values;  // one per index; an index not read is empty
};

struct Node {
  Addr addr;
  Identity identity;
  std::vector<Param> params;
  bool complete{false};  // the menu was read (status 00) and the walk was not cancelled; single reads may still have failed
};

struct WriteResult {
  const char *error{nullptr};
  bool sent{false};   // the SET went out; false: nothing was sent (validation, policy, line busy, cancelled)
  bool acked{false};  // sent and not acked (NO_ACK, INTERRUPTED): the outcome is unknown, so it was read back
  uint8_t status{0};  // of the acknowledgement; not 0 is REFUSED, which does not prove nothing changed (spec 4.3)
  bool read_back{false};
  const char *read_error{nullptr};  // the read-back's transport error, if it got no answer
  Bytes value_after;
};

class CuClient {
 public:
  // policy: what this client's owner allows for commands and writes. reads: the policy of its reads, discovery and
  // Stop, read_only() or one that wraps it (an owner that puts every frame it sends through one policy).
  CuClient(transport::Bus &bus, const transport::Policy &policy, const transport::Policy &reads = read_only());

  // WHO (00/04) to everyone, every reply for 700 ms (spec 4.5: the first reply need not be the control unit). A reply
  // from a broadcast or wildcard address (spec 2.3) is not a node: left out.
  OpId discover(std::function<void(const Discovery &)> done, uint32_t now);
  OpId identity(Addr cu, std::function<void(const Identity &)> done, uint32_t now);
  // Any node's product, hardware and firmware (00/09, 0A, 0B; spec 5.1, 6.1), for a list of the bus: only those three
  // fields are set, and nothing this client knows of the node changes.
  OpId about(Addr a, std::function<void(const Identity &)> done, uint32_t now);
  // INFO 04/08, the command list (spec 4.5): what command() allows. error: no reply, refused, or no list of the shape
  // spec 4.5 gives (01 00 F2 61: 1 byte, standard, unit F2, a list by value).
  OpId commands(Addr cu, std::function<void(const char *error)> done, uint32_t now);
  // 04/01 (spec 8.1).
  OpId status(Addr cu, std::function<void(const Status &)> done, uint32_t now);
  // 04/11 by its descriptor, which is read once per node (and its 04/10 ratio, type 25), every index (spec 4.4).
  // each, if set, gets every index as its reply comes in. A read with no reply ends the operation.
  OpId positions(Addr cu, std::function<void(const Positions &)> done, uint32_t now,
                 std::function<void(const proto::Desc &, size_t index, const Position &)> each = nullptr);
  // GET 04/0F once (a safe read, spec 5.2), remembered per node until forget(). No interpretation of the positions.
  OpId goto_supported(Addr cu, std::function<void(const Goto &)> done, uint32_t now);
  // One SET of 04/0F (spec 5.2). Refused, nothing sent, unless this node answered goto_supported with support; leaf 1
  // 0-1000; leaf 2 0-1000 or FFFF, FFFF on a single-leaf unit. Byte 0 and the mode byte are 00 here and never exposed.
  // Run-command class: through the owner's command policy. The result follows a 00 acknowledgement by a short window
  // for a state or movement event from the unit (moved); tick() ends that window. Untested on hardware.
  OpId go_to(Addr cu, uint32_t leaf1, uint32_t leaf2, std::function<void(const GotoResult &)> done, uint32_t now);
  // One SET of 04/DE with no data (spec 5.2): starts the power self-test, which the unit holds back while a manoeuvre
  // runs; read_param of 04/DE gives its result. Through the owner's write policy, never repeated, nothing read back (the
  // GET is the result, not the SET's value). Untested on hardware.
  OpId self_test(Addr cu, std::function<void(const WriteResult &)> done, uint32_t now);
  void tick(uint32_t now);
  // Identity, then the menu 00/10 (spec 4.6): INFO and the value of each item.
  OpId walk(Addr cu, std::function<void(const Node &)> done, uint32_t now);
  // The menu 00/10 alone (spec 4.6), all its pages: entries <flags> <register>. error: no reply, refused. profile: the
  // data byte, the profile of the device asked: 04 a control unit, 11 a power supply (spec 4.6).
  OpId menu(Addr cu, std::function<void(const char *error, const Bytes &menu)> done, uint32_t now, uint8_t profile = 4);
  // A receiver's information menu 00/0F (spec 5.1, 6.1), in the same entries; receivers have no 00/10 menu (spec 4.6).
  OpId info_menu(Addr a, std::function<void(const char *error, const Bytes &menu)> done, uint32_t now);
  // The descriptor unless a walk of this node has it (a type-25 one with its 04/10 ratio, read once per node, spec 4.5),
  // then the value. want, if set, picks what to GET once the descriptor is in: index -1 for a register without indexes,
  // else each index (spec 4.4); an index not wanted stays empty. No GET after an INFO that got no answer. Never the value
  // of a SECRET or NEVER_READ register, or of a PIN, password, execute or clear descriptor (spec 4.5), whatever the
  // policy allows: a secret is read only through a call made for it (OxiClient::read_config with ConfigRead::WORD_PIN),
  // under a policy that lists it (AllowList's secret_gets).
  OpId read_param(Addr cu, uint8_t dev, uint8_t reg, std::function<void(const Param &)> done, uint32_t now,
                  std::function<bool(const Param &, int index)> want = nullptr);
  // Validated against the descriptor first (spec 4.4, 9.1), one SET, never repeated, then the written index read back,
  // also after a refusal (spec 4.3) and after a SET that went out without an acknowledgement. index: -1 for a
  // register without indexes. cu must be the node p was read from. confirmed is needed when the register is DANGER,
  // the descriptor is an execute or clear type (spec 4.5), the menu marks it an action, or p.confirm.
  OpId write_param(Addr cu, const Param &p, int index, uint32_t value, bool confirmed,
                   std::function<void(const WriteResult &)> done, uint32_t now);
  void cancel(OpId id);
  // No operation running or waiting (commands and Stops are not operations).
  bool idle() const { return ops_.idle(); }
  // Forgets what was read from this node (command list, 04/10 ratio, 04/11 descriptor, a walk's parameters): a node
  // that came back may be another unit.
  void forget(Addr a);

  // Commands are not operations: they go straight to the bus and return its ticket, cancelled with Bus::cancel.
  // Run command (spec 3.1) from our address, straight to the bus, to one device only. Refused with NO_LIST until this
  // node's 04/08 list was read (identity or commands), NOT_LISTED if the list lacks cmd. 02 is the exact Stop.
  // Returns the ticket, 0 if refused (done has had FAILED).
  transport::Ticket command(Addr cu, uint8_t cmd, transport::Callback done, uint32_t now);
  // The exact Stop, always allowed to one device (spec 3.2, 9.2).
  transport::Ticket stop(Addr cu, transport::Callback done, uint32_t now);

  // Feed every frame the bus taps (Bus::set_tap). Received state and movement events reach the handlers below,
  // whatever their TO (spec 3.4).
  void tap(char dir, const uint8_t *f, size_t n, uint32_t now);
  std::function<void(Addr from, const proto::StateEvent &)> on_state;
  std::function<void(Addr from, const proto::MovementEvent &)> on_movement;

 private:
  struct Known {
    Bytes commands;
    uint32_t ratio{0};
    bool has_pos{false};
    proto::Desc pos;  // 04/11
    bool has_goto{false}, goto_ok{false}, goto_single{false};  // 04/0F (spec 5.2)
    std::vector<Param> params;
  };
  // A go_to's moved window: the unit answered 00, so the client waits for an event from it, no frames of its own.
  struct MoveWatch {
    bool active{false};
    bool early{false}, seen{false};  // before the ACK: a motion event from node is remembered, not reported yet
    Addr node{};
    uint32_t until{0};
    std::shared_ptr<GotoResult> res;
    std::function<void(const GotoResult &)> done;
  };
  void finish_watch_(bool moved);
  struct Walk;
  Known &known_(Addr a);
  void read_(transport::Request r, std::function<void(const transport::Result &)> cb);
  void identity_(Addr a, std::shared_ptr<Identity> id, Next then, size_t from = 0, size_t to = SIZE_MAX);
  void values_(Addr a, Param *p, int retries, Next then, std::function<bool(int)> want = nullptr);
  void describe_(Addr a, Param *p, uint32_t ratio, Next then, bool fetch_ratio = false);
  void menu_(std::shared_ptr<Walk> w, size_t i);
  void finish_walk_(std::shared_ptr<Walk> w);
  OpId menu_read_(transport::Request q, std::function<void(const char *, const Bytes &)> done, uint32_t now);
  void positions_(Addr a, std::shared_ptr<Positions> ps, std::function<void(const proto::Desc &, size_t, const Position &)> each,
                  Next then);

  transport::Bus &bus_;
  const transport::Policy &policy_;
  const transport::Policy &reads_;
  Ops ops_;
  std::map<uint16_t, Known> known_map_;
  MoveWatch watch_;
  bool in_goto_{false};  // the running operation is a go_to whose SET may not have left yet
};

}  // namespace bust4::roles
