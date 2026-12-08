// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/roles/cu.h"
#include <algorithm>
#include "bust4/proto/names.h"
#include "bust4/proto/safety.h"

namespace bust4::roles {

using namespace proto;
using transport::Request;
using transport::Result;

const char *const NOT_LISTED = "the device does not list this command (04/08)";
const char *const NO_LIST = "command list not read yet";
const char *const NOT_UNICAST = "not one device: a broadcast or wildcard address";
const char *const WRONG_NODE = "not the node this parameter was read from";
const char *const NOT_WRITABLE = "not offered for editing, or a format that is not written";
const char *const BAD_INDEX = "index missing or out of range for this register";
const char *const GOTO_UNSUPPORTED = "the node did not answer 04/0F with 6 bytes: nothing sent";
const char *const BAD_INFO = "the descriptor (INFO) is malformed";
const char *const GOTO_TARGET = "leaf 1 0-1000; leaf 2 0-1000 or FFFF, FFFF on a single-leaf unit";
const char *const STOPPED = "a Stop came between the request and its turn: nothing sent";

namespace {
constexpr uint32_t WHO_WAIT_MS = 700;
// A status 00 does not mean the gate moves (spec 5.2): wait this long for a state or movement event from the unit.
constexpr uint32_t MOVED_WINDOW_MS = 3000;
constexpr uint8_t SKIP = NEVER_READ | SECRET | NO_SWEEP;  // registers a walk does not read

// One device: not all series (FF) and not all endpoints (7F); the tool flag is ignored (spec 2.3).
bool unicast(Addr a) { return a.a != 0xFF && (a.e & 0x7F) != 0x7F; }

std::string key(uint8_t dev, uint8_t reg) {
  char t[8];
  snprintf(t, sizeof t, "%02X/%02X", dev, reg);
  return t;
}

// A parameter as the walk finds it. menu_flags: the menu entry's flags (spec 4.6), 0 outside the menu.
Param make(Addr node, uint8_t dev, uint8_t reg, bool in_menu, std::string path, uint8_t menu_flags) {
  Param p;
  p.node = node;
  p.menu_action = menu_action(dev, reg);
  p.dev = dev;
  p.reg = reg;
  p.in_menu = in_menu;
  p.path = std::move(path);
  const uint8_t f = reg_flags(dev, reg);
  p.confirm = (f & DANGER) || p.menu_action;
  // The floor never sends a SET of 04/11 or 04/13 (spec 9.1), so they are not offered even when the menu does.
  // 20: the installer can set it (spec 4.6), the client's role.
  p.writable = in_menu && (menu_flags & 0x20) && !(dev == 4 && (reg == 0x11 || reg == 0x13));
  p.no_read = f & SKIP;
  return p;
}

// What the descriptor says about handling (spec 4.5): type-25 positions shown through the ratio, execute and clear
// are triggers: confirmed, never read; a PIN or password is never read; an unsupported format is never written.
void adopt(Param &p, uint32_t ratio) {
  if (!(p.dev == 4 && p.reg == 0x10)) apply_ratio(p.desc, ratio);  // the ratio itself is not divided by itself
  if (p.desc.type == 0x80 || p.desc.type == 0x82) p.confirm = p.no_read = true;
  if (p.desc.type == 0x0E || p.desc.type == 0x0F) p.no_read = true;
  if (p.desc.read_only) p.writable = false;
}

}  // namespace

bool menu_action(uint8_t dev, uint8_t reg) { return dev == 4 && (reg == 0x0A || reg == 0x0B || reg == 0x0C); }

namespace {
uint16_t node_key(Addr a) { return uint16_t(a.a << 8 | (a.e & 0x7F)); }

// The command list as spec 4.5 gives it, 01 00 F2 61: 1 byte, standard type, unit F2, a list by value. Anything else is
// not a command list: its items would allow commands nobody listed. Empty if it is not one.
Bytes command_list(const Bytes &v) {
  const Desc d = parse_desc(v.data(), v.size());
  const bool shaped = d.ok && d.kind == Kind::LIST && d.size == 1 && d.type == 0x00 && d.unit == 0xF2 && d.flags == 0x61;
  return shaped ? d.items : Bytes{};
}
}  // namespace

struct CuClient::Walk {
  Node node;
  bool menu_answered{false};
  Bytes menu;
  std::vector<std::string> stack;
  std::function<void(const Node &)> done;
};

CuClient::CuClient(transport::Bus &bus, const transport::Policy &policy, const transport::Policy &reads)
    : bus_(bus), policy_(policy), reads_(reads), ops_(bus) {}

CuClient::Known &CuClient::known_(Addr a) { return known_map_[node_key(a)]; }

void CuClient::cancel(OpId id) { ops_.cancel(id); }

void CuClient::forget(Addr a) { known_map_.erase(node_key(a)); }

void CuClient::read_(Request r, std::function<void(const Result &)> cb) {
  ops_.submit(std::move(r), reads_, [cb = std::move(cb)](const Result &res, bool) { cb(res); });
}

// ---------------- discovery and identity

OpId CuClient::discover(std::function<void(const Discovery &)> done, uint32_t now) {
  return ops_.add(
      [this, done] {
        transport::Match m;
        m.dmp = true;
        m.dev = 0;
        m.reg = 4;
        m.op = OP_GET;
        m.me = bus_.me();
        const Bytes who = link::make_frame(link::BROADCAST, bus_.me(), link::DMP, dmp_get(0, 4));
        ops_.submit(Request::exchange(who, m, WHO_WAIT_MS, 0, true), reads_, [this, done](const Result &r, bool) {
          Discovery d;
          d.error = r.error;
          for (const Bytes &f : r.replies) {
            View v{f.data(), f.size()};
            if (proto::status(v) != 0 || !data_len(v) || !unicast(v.from())) continue;
            if (std::none_of(d.nodes.begin(), d.nodes.end(), [&](const Found &n) { return n.addr == v.from(); }))
              d.nodes.push_back({v.from(), data(v)[0]});
          }
          done(d);
          ops_.done();
        });
      },
      [done](const char *why) {
        Discovery d;
        d.error = why;
        done(d);
      },
      now);
}

// 00/08 09 0A 0B 0C 20 as text, 00/07 as hex, 04/00, INFO 04/08, 04/10, in this order; steps from to to (a part of
// them leaves what is known of the node as it was).
void CuClient::identity_(Addr a, std::shared_ptr<Identity> id, Next then, size_t from, size_t to) {
  struct Step {
    uint8_t dev, reg, op;
  };
  static const Step S[] = {{0, 0x08, OP_GET}, {0, 0x09, OP_GET}, {0, 0x0A, OP_GET}, {0, 0x0B, OP_GET},
                           {0, 0x0C, OP_GET}, {0, 0x20, OP_GET}, {0, 0x07, OP_GET}, {4, 0x00, OP_GET},
                           {4, 0x08, OP_INFO}, {4, 0x10, OP_GET}};
  auto answered = std::make_shared<bool>(false);
  const size_t all = sizeof S / sizeof *S;
  const bool whole = from == 0 && to >= all;
  each(
      ops_, from, std::min(to, all),
      [this, a, id, answered](size_t i, Next next) {
        read_(Request::read(a, S[i].dev, S[i].reg, S[i].op), [id, answered, i, next](const Result &r) {
          if (r.event == Result::DONE) *answered = true;
          if (r.event == Result::DONE && r.status == 0) {
            const Bytes &v = r.value;
            std::string *text[] = {&id->maker, &id->product, &id->hw, &id->fw, &id->description, &id->product_code};
            if (i < 6) *text[i] = ascii_or_hex(v.data(), v.size());
            else if (i == 6) id->mac = link::hex(v, "");
            else if (i == 7 && !v.empty()) id->automation_type = v[0];
            else if (i == 8) id->commands = command_list(v);
            else if (i == 9) id->ratio = be_value(v.data(), v.size());
          }
          next();
        });
      },
      [this, a, id, answered, then, whole] {
        id->error = ops_.cancelled() ? transport::CANCELLED : *answered ? nullptr : transport::NO_REPLY;
        if (!whole) return then();
        Known &k = known_(a);
        k.commands = id->commands;  // a failed or empty read allows nothing (fails closed), not the list of before
        if (id->ratio) k.ratio = id->ratio;
        then();
      });
}

OpId CuClient::about(Addr a, std::function<void(const Identity &)> done, uint32_t now) {
  return ops_.add(
      [this, a, done] {
        auto id = std::make_shared<Identity>();
        identity_(
            a, id,
            [this, id, done] {
              done(*id);
              ops_.done();
            },
            1, 4);  // 00/09, 0A, 0B
      },
      [done](const char *why) {
        Identity id;
        id.error = why;
        done(id);
      },
      now);
}

OpId CuClient::identity(Addr cu, std::function<void(const Identity &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        auto id = std::make_shared<Identity>();
        identity_(cu, id, [this, id, done] {
          done(*id);
          ops_.done();
        });
      },
      [done](const char *why) {
        Identity id;
        id.error = why;
        done(id);
      },
      now);
}

// ---------------- parameters

namespace {
// No descriptor read (no answer, absent, malformed): no GET, it could be a trigger or a secret. F0 says the register
// exists without one: the answer of those the spec gives a format for (spec 4.3, 4.5).
// MC800 CHA00b answers 04/DE's INFO with F2 and its GET works (spec 4.5).
bool desc_allows_get(const Param &p) {
  return p.status == 0xF0 || (!p.error && !p.status && p.desc.ok) || (p.status == 0xF2 && p.dev == 4 && p.reg == 0xDE);
}
}  // namespace

// fetch_ratio: a type-25 descriptor takes this node's 04/10, read now if nothing read it yet (spec 4.5); else ratio.
void CuClient::describe_(Addr a, Param *p, uint32_t ratio, Next then, bool fetch_ratio) {
  read_(Request::read(a, p->dev, p->reg, OP_INFO), [this, a, p, ratio, then, fetch_ratio](const Result &r) {
    if (r.event != Result::DONE) {
      p->error = r.error;
      return then();
    }
    p->status = r.status;
    p->desc = Desc{};  // nothing of an earlier answer stays: its type could suppress or allow the GET
    if (r.status == 0xF0 && !r.value.empty()) {  // absence is F0 with no data (spec 4.5): anything else is malformed
      p->status = 0;
      p->error = BAD_INFO;
      return then();
    }
    if (r.status) return then();
    p->desc = parse_desc(r.value.data(), r.value.size());
    if (!p->desc.ok) {  // a malformed INFO is a failed read, not an answered one with nothing in it
      p->error = BAD_INFO;
      return then();
    }
    if (!fetch_ratio || p->desc.type != 0x25 || known_(a).ratio || (p->dev == 4 && p->reg == 0x10)) {
      adopt(*p, fetch_ratio ? known_(a).ratio : ratio);
      return then();
    }
    read_(Request::read(a, 4, 0x10), [this, a, p, then](const Result &q) {
      if (q.event != Result::DONE) p->error = q.error;
      else if (q.status == 0) known_(a).ratio = be_value(q.value.data(), q.value.size());
      adopt(*p, known_(a).ratio);  // still 0: shown raw, without a unit (proto::apply_ratio)
      then();
    });
  });
}

// Every index of an indexed register (spec 4.4) that want takes, else the plain value (want(-1)). A refused index does
// not hide behind a good one after it; a read with no answer ends it with status FF and its error.
void CuClient::values_(Addr a, Param *p, int retries, Next then, std::function<bool(int)> want) {
  if (p->no_read) return then();
  if (p->desc.ok && p->desc.idx_count && (p->desc.flags & 0x80)) {
    p->values.assign(p->desc.idx_count, Bytes{});
    p->status = 0;
    auto failed = std::make_shared<bool>(false);
    each(
        ops_, 0, p->desc.idx_count,
        [this, a, p, retries, failed, want](size_t i, Next next) {
          if (*failed || (want && !want(int(i)))) return next();
          Request r = Request::read_index(a, p->dev, p->reg, uint8_t(i));
          r.retries = retries;
          read_(std::move(r), [p, i, failed, next](const Result &res) {
            if (res.event != Result::DONE) {
              p->status = 0xFF;
              p->error = res.error;
              *failed = true;
              return next();
            }
            if (res.status) p->status = res.status;
            if (res.status == 0 && res.value.size() >= 2) p->values[i].assign(res.value.begin() + 1, res.value.end());
            next();
          });
        },
        then);
    return;
  }
  if (want && !want(-1)) return then();
  Request r = Request::read(a, p->dev, p->reg);
  r.retries = retries;
  if (p->desc.ok) r.size = p->desc.size;
  read_(std::move(r), [p, then](const Result &res) {
    if (res.event != Result::DONE) {
      p->status = 0xFF;
      p->error = res.error;
    } else {
      p->status = res.status;
      p->values.assign(1, res.status == 0 ? res.value : Bytes{});
    }
    then();
  });
}

// ---------------- walk

OpId CuClient::walk(Addr cu, std::function<void(const Node &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        auto w = std::make_shared<Walk>();
        w->node.addr = cu;
        w->done = done;
        auto id = std::make_shared<Identity>();
        identity_(cu, id, [this, w, id] {
          w->node.identity = *id;
          if (ops_.cancelled()) return finish_walk_(w);
          // The menu, profile 04 (spec 4.6).
          read_(Request::read(w->node.addr, 0, 0x10, OP_GET, {4}), [this, w](const Result &r) {
            w->menu_answered = r.event == Result::DONE && r.status == 0;  // a refused menu is no menu (spec 4.3)
            if (w->menu_answered) w->menu = r.value;
            menu_(w, 0);
          });
        });
      },
      [done, cu](const char *) {
        Node n;
        n.addr = cu;
        done(n);
      },
      now);
}

// Entries <flags> <register> (spec 4.6): flags 07 indent, 08 group, 10/20 installer can read/set, 40/80 user can read/set.
void CuClient::menu_(std::shared_ptr<Walk> w, size_t) {
  // Through each(): headings and empty entries end their step at once, so a long menu cannot nest a level per entry
  each(
      ops_, 0, w->menu.size() / 2,
      [this, w](size_t k, Next next) {
        const uint8_t fl = w->menu[2 * k], reg = w->menu[2 * k + 1];
        if (!fl) return next();
        const int indent = fl & 7;
        if (fl & 8) {
          const char *name = reg_name(4, reg);
          w->stack.resize(std::max(indent, 1));
          w->stack[std::max(indent - 1, 0)] = name ? name : key(4, reg);
          return next();
        }
        std::string path;
        for (int d = 0; d < indent && d < int(w->stack.size()); d++) {
          if (w->stack[d].empty()) continue;
          if (!path.empty()) path += " / ";
          path += w->stack[d];
        }
        w->node.params.push_back(make(w->node.addr, 4, reg, true, path, fl));
        Param *p = &w->node.params.back();  // stable: nothing is added until this entry is read
        const Addr a = w->node.addr;
        describe_(a, p, w->node.identity.ratio, [this, a, p, next] {
          if (ops_.cancelled()) return next();
          if (!desc_allows_get(*p)) return next();
          values_(a, p, 2, next);
        });
      },
      [this, w] { finish_walk_(w); });
}

void CuClient::finish_walk_(std::shared_ptr<Walk> w) {
  // No menu: an empty parameter list must not look like a real one.
  w->node.complete = w->menu_answered && !ops_.cancelled();
  Known &k = known_(w->node.addr);
  k.params = w->node.params;
  for (const Param &p : k.params)
    if (p.dev == 4 && p.reg == 0x11 && p.desc.ok) {
      k.pos = p.desc;
      k.has_pos = true;
    }
  w->done(w->node);
  ops_.done();
}

// ---------------- single parameters

OpId CuClient::read_param(Addr cu, uint8_t dev, uint8_t reg, std::function<void(const Param &)> done, uint32_t now,
                          std::function<bool(const Param &, int)> want) {
  return ops_.add(
      [this, cu, dev, reg, done, want] {
        auto p = std::make_shared<Param>();
        bool cached = false;
        for (const Param &e : known_(cu).params)
          if (e.dev == dev && e.reg == reg) {
            *p = e;
            p->error = nullptr;
            cached = true;
          }
        auto finish = [this, p, done] {
          done(*p);
          ops_.done();
        };
        auto read = [this, cu, p, finish, want] {
          if (p->error) return finish();  // the descriptor's read got no answer: no GET behind it
          // An explicit read may read what a walk skips, unless the read itself is not allowed.
          const uint8_t t = p->desc.type;
          p->no_read = (reg_flags(p->dev, p->reg) & (NEVER_READ | SECRET)) || t == 0x0E || t == 0x0F || t == 0x80 || t == 0x82;
          std::function<bool(int)> pick;
          if (want) pick = [p, want](int i) { return want(*p, i); };
          values_(cu, p.get(), 2, finish, pick);
        };
        if (cached && p->desc.ok) return read();
        if (cached) {  // the walk got no usable descriptor: ask again, and GET only as the walk would (no blind GET)
          p->values.clear();
          p->status = 0xFF;
          return describe_(cu, p.get(), 0, [p, read, finish] { desc_allows_get(*p) ? read() : finish(); }, true);
        }
        *p = make(cu, dev, reg, false, "", 0);
        describe_(cu, p.get(), 0, [p, read, finish] {
          if (!desc_allows_get(*p)) return finish();  // as the walk: no GET of an unclassified register
          // Outside a menu, writable is what the descriptor allows.
          const Kind k = p->desc.kind;
          p->writable = p->desc.ok && !p->desc.read_only && (k == Kind::RANGE || k == Kind::LIST || k == Kind::TRIGGER) &&
                        !(p->dev == 4 && (p->reg == 0x11 || p->reg == 0x13));
          read();
        }, true);
      },
      [done, dev, reg](const char *why) {
        Param p;
        p.dev = dev;
        p.reg = reg;
        p.error = why;
        done(p);
      },
      now);
}

OpId CuClient::write_param(Addr cu, const Param &p, int index, uint32_t value, bool confirmed,
                           std::function<void(const WriteResult &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, p, index, value, confirmed, done] {
        auto res = std::make_shared<WriteResult>();
        auto finish = [this, res, done] {
          done(*res);
          ops_.done();
        };
        const Desc &d = p.desc;
        const bool indexed = d.ok && (d.flags & 0x80) && d.idx_count;
        // Recomputed here, not taken from p.confirm alone: a caller-built Param cannot drop a reason to confirm.
        const bool needs_confirm = p.confirm || menu_action(p.dev, p.reg) || (reg_flags(p.dev, p.reg) & DANGER) ||
                                   (d.ok && (d.type == 0x80 || d.type == 0x82));
        if (!unicast(cu) || !cu.same_node(p.node)) res->error = WRONG_NODE;
        else if (needs_confirm && !confirmed) res->error = NEEDS_CONFIRM;
        else if (!p.writable) res->error = NOT_WRITABLE;
        else if (indexed ? index < 0 || index >= d.idx_count : index >= 0) res->error = BAD_INDEX;
        else if (const char *why = validate(d, value)) res->error = why;  // spec 4.4, 9.1
        else if (d.size < 1 || d.size > 4) res->error = "register is not numeric";
        if (res->error) return finish();
        Bytes wire;
        if (indexed) wire.push_back(uint8_t(index));
        for (int i = d.size - 1; i >= 0; i--) wire.push_back(uint8_t(value >> (8 * i)));
        // No sequence numbers (spec 4.2): a late acknowledgement of an older SET of this register would pass for this one.
        ops_.submit(Request::write(cu, p.dev, p.reg, wire), policy_, [this, cu, p, index, res, finish](const Result &r, bool sent) {
          res->sent = sent;
          if (r.event != Result::DONE) {
            res->error = r.error;  // NO_ACK or INTERRUPTED once it went out: the outcome is unknown, read it back
            if (!sent) return finish();
          } else {
            res->acked = true;
            res->status = r.status;
            if (r.status) res->error = REFUSED;  // read back all the same: a refusal is not proof of no change (spec 4.3)
          }
          // A trigger (by the tables or by its execute or clear descriptor, spec 4.5) has nothing to read
          if ((reg_flags(p.dev, p.reg) & (NEVER_READ | SECRET)) || (p.desc.ok && (p.desc.type == 0x80 || p.desc.type == 0x82)))
            return finish();
          auto q = std::make_shared<Param>(p);
          q->no_read = false;
          q->error = nullptr;
          // Issued after the SET's exchange, so its reply is from after the write (but see ops.h on stale replies). Only
          // the written index: another index's failure says nothing about this one.
          values_(cu, q.get(), 2, [this, q, index, res, finish] {
            const size_t i = index < 0 ? 0 : size_t(index);
            if (q->status == 0 && i < q->values.size() && q->values[i].size() == q->desc.size) {
              res->read_back = true;
              res->value_after = q->values[i];
            } else {
              res->read_error = q->error;
              if (ops_.cancelled() && !res->error) res->error = transport::CANCELLED;
            }
            finish();
          }, [index](int i) { return i == index; });
        });
      },
      [done](const char *why) {
        WriteResult r;
        r.error = why;
        done(r);
      },
      now);
}

// ---------------- status

OpId CuClient::commands(Addr cu, std::function<void(const char *)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        read_(Request::read(cu, 4, 0x08, OP_INFO), [this, cu, done](const Result &r) {
          const char *error = r.event != Result::DONE ? r.error : r.status ? REFUSED : nullptr;
          const Bytes list = error ? Bytes{} : command_list(r.value);
          if (!error && list.empty()) error = "no command list of the spec 4.5 shape in the reply";
          known_(cu).commands = list;  // a failed refresh allows nothing, not the list of before
          done(error);
          ops_.done();
        });
      },
      done, now);
}

OpId CuClient::menu(Addr cu, std::function<void(const char *, const Bytes &)> done, uint32_t now, uint8_t profile) {
  return menu_read_(Request::read(cu, 0, 0x10, OP_GET, {profile}), std::move(done), now);  // the profile asked (spec 4.6)
}

OpId CuClient::info_menu(Addr a, std::function<void(const char *, const Bytes &)> done, uint32_t now) {
  return menu_read_(Request::read(a, 0, 0x0F), std::move(done), now);  // spec 6.1
}

OpId CuClient::menu_read_(Request q, std::function<void(const char *, const Bytes &)> done, uint32_t now) {
  return ops_.add(
      [this, q, done] {
        read_(q, [this, done](const Result &r) {
          const char *error = r.event != Result::DONE ? r.error : r.status ? REFUSED : nullptr;
          done(error, error ? Bytes{} : r.value);
          ops_.done();
        });
      },
      [done](const char *why) { done(why, Bytes{}); }, now);
}

OpId CuClient::status(Addr cu, std::function<void(const Status &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        read_(Request::read(cu, 4, 0x01), [this, done](const Result &r) {
          Status st;
          const Bytes &b = r.value;
          if (r.event != Result::DONE || r.status || b.empty()) {
            st.error = r.event != Result::DONE ? r.error : REFUSED;
          } else {
            st.raw = b;
            st.state = b[0];
            if (b.size() > 1) {
              st.flags = b[1];
              st.battery = !(b[1] & 0x20);
              st.builtin_radio = !(b[1] & 0x40);
              st.modular = !(b[1] & 0x80);
            }
            if (b.size() > 2) st.last = b[2];
            if (b.size() > 3) st.advanced = b[3];
            if (b.size() > 6 && st.modular) {
              st.has_modules = true;
              st.installed = b[4];
              st.in_error = b[5];
              st.in_boot = b[6];
            }
          }
          done(st);
          ops_.done();
        });
      },
      [done](const char *why) {
        Status s;
        s.error = why;
        done(s);
      },
      now);
}

OpId CuClient::positions(Addr cu, std::function<void(const Positions &)> done, uint32_t now,
                         std::function<void(const Desc &, size_t, const Position &)> on_value) {
  return ops_.add(
      [this, cu, done, on_value] {
        auto ps = std::make_shared<Positions>();
        auto finish = [this, ps, done] {
          if (ops_.cancelled()) ps->error = transport::CANCELLED;
          done(*ps);
          ops_.done();
        };
        if (known_(cu).has_pos) return positions_(cu, ps, on_value, finish);
        // The descriptor of 04/11, once per node: size, indexes and unit differ per product (spec 4.5).
        read_(Request::read(cu, 4, 0x11, OP_INFO), [this, cu, ps, on_value, finish](const Result &info) {
          if (info.event != Result::DONE) {
            ps->error = info.error;
            return finish();
          }
          Known &k = known_(cu);
          k.has_pos = true;
          if (info.status == 0) k.pos = parse_desc(info.value.data(), info.value.size());
          if (!k.pos.ok || k.pos.type != 0x25 || k.ratio) {
            apply_ratio(k.pos, k.ratio);
            return positions_(cu, ps, on_value, finish);
          }
          read_(Request::read(cu, 4, 0x10), [this, cu, ps, on_value, finish](const Result &ratio) {
            Known &k = known_(cu);
            if (ratio.event == Result::DONE && ratio.status == 0) k.ratio = be_value(ratio.value.data(), ratio.value.size());
            apply_ratio(k.pos, k.ratio);
            positions_(cu, ps, on_value, finish);
          });
        });
      },
      [done](const char *why) {
        Positions p;
        p.error = why;
        done(p);
      },
      now);
}

void CuClient::positions_(Addr a, std::shared_ptr<Positions> ps, std::function<void(const Desc &, size_t, const Position &)> on_value,
                          Next then) {
  const Desc d = known_(a).pos;
  ps->desc = d;
  const bool indexed = d.ok && d.idx_count && (d.flags & 0x80);
  Position unread;
  unread.error = transport::NO_REPLY;
  ps->values.assign(indexed ? d.idx_count : 1, unread);
  // The value's size is the product's: a barrier's position is 1 byte. A value of another size is not this register's.
  auto got = [ps, d, on_value](size_t i, const Result &r, size_t skip) {
    Position &p = ps->values[i];
    const size_t n = r.value.size() > skip ? r.value.size() - skip : 0;
    if (r.event != Result::DONE) p.error = ps->error = r.error;
    else if (r.status) p.error = REFUSED;
    else if (!n || (d.ok && d.size && n != d.size)) p.error = "a value of another size than its descriptor's";
    else {
      p.error = nullptr;
      p.raw = be_value(r.value.data() + skip, n);
      p.text = d.ok ? format_value(d, r.value.data() + skip, n) : std::to_string(p.raw);
    }
    if (on_value) on_value(d, i, p);
  };
  if (indexed) {
    each(
        ops_, 0, d.idx_count,
        [this, a, ps, got](size_t i, Next next) {
          if (ps->error) return next();  // no reply: the unit is not answering, the rest is not read
          read_(Request::read_index(a, 4, 0x11, uint8_t(i)), [got, i, next](const Result &r) {
            got(i, r, 1);
            next();
          });
        },
        then);
    return;
  }
  read_(Request::read(a, 4, 0x11), [got, then](const Result &r) {
    got(0, r, 0);
    then();
  });
}

// ---------------- go to position (spec 5.2)

// One safe GET. Supported: status 00 and exactly 6 bytes (single leaf: bytes 4-5 FFFF). FD, another status or another
// size is not support. Remembered per node; forget() drops it with the rest.
OpId CuClient::goto_supported(Addr cu, std::function<void(const Goto &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        read_(Request::read(cu, 4, 0x0F), [this, cu, done](const Result &r) {
          Goto g;
          if (r.event != Result::DONE) {
            g.error = r.error;
          } else {
            g.supported = r.status == 0 && r.value.size() == 6;
            if (g.supported) {
              g.single_leaf = r.value[4] == 0xFF && r.value[5] == 0xFF;
              g.value = r.value;
            }
            Known &k = known_(cu);
            k.has_goto = true;
            k.goto_ok = g.supported;
            k.goto_single = g.single_leaf;
          }
          done(g);
          ops_.done();
        });
      },
      [done](const char *why) {
        Goto g;
        g.error = why;
        done(g);
      },
      now);
}

void CuClient::finish_watch_(bool moved) {
  if (!watch_.active) return;
  const auto res = watch_.res;
  auto done = std::move(watch_.done);
  watch_ = MoveWatch{};
  in_goto_ = false;
  res->moved = moved;
  done(*res);
  ops_.done();
}

void CuClient::tick(uint32_t now) {
  if (!watch_.active || int32_t(now - watch_.until) < 0) return;
  ops_.set_now(now);  // the next operation submits at this time, not at the SET's acknowledgement
  finish_watch_(false);
}

OpId CuClient::self_test(Addr cu, std::function<void(const WriteResult &)> done, uint32_t now) {
  return ops_.add(
      [this, cu, done] {
        auto finish = [this, done](const WriteResult &w) {
          done(w);
          ops_.done();
        };
        if (!unicast(cu)) {
          WriteResult w;
          w.error = NOT_UNICAST;
          return finish(w);
        }
        ops_.submit(Request::write(cu, 4, 0xDE, {}), policy_, [finish](const Result &r, bool sent) {
          WriteResult w;
          w.sent = sent;
          w.acked = r.event == Result::DONE;
          w.status = r.status;
          w.error = !w.acked ? r.error : r.status ? REFUSED : nullptr;
          finish(w);
        });
      },
      [done](const char *why) {
        WriteResult w;
        w.error = why;
        done(w);
      },
      now);
}

OpId CuClient::go_to(Addr cu, uint32_t leaf1, uint32_t leaf2, std::function<void(const GotoResult &)> done,
                     uint32_t now) {
  const uint32_t stops = bus_.stops();  // a Stop by any client after the request, before its turn, refuses it
  return ops_.add(
      [this, cu, leaf1, leaf2, done, stops] {
        auto res = std::make_shared<GotoResult>();
        auto finish = [this, res, done] {
          in_goto_ = false;
          done(*res);
          ops_.done();
        };
        const Known &k = known_(cu);
        if (bus_.stops() != stops) res->error = STOPPED;
        else if (!unicast(cu)) res->error = NOT_UNICAST;
        else if (!k.has_goto || !k.goto_ok) res->error = GOTO_UNSUPPORTED;
        else if (leaf1 > 1000 || (leaf2 != 0xFFFF && leaf2 > 1000)) res->error = GOTO_TARGET;
        else if (k.goto_single && leaf2 != 0xFFFF) res->error = GOTO_TARGET;
        if (res->error) return finish();
        // spec 5.2: byte 0 unused, mode 00 goes to the target; the targets are big-endian.
        in_goto_ = true;  // a Stop now withdraws this SET if its frame has not left
        const Bytes wire{0x00, 0x00, uint8_t(leaf1 >> 8), uint8_t(leaf1), uint8_t(leaf2 >> 8), uint8_t(leaf2)};
        watch_ = MoveWatch{};
        ops_.submit(Request::write(cu, 4, 0x0F, wire), policy_, [this, cu, res, finish, done](const Result &r, bool sent) {
          const bool seen = watch_.seen;
          watch_ = MoveWatch{};
          res->sent = sent;
          if (r.event != Result::DONE) {
            res->error = r.error;
            return finish();
          }
          res->acked = true;
          res->status = r.status;
          if (r.status) {
            res->error = REFUSED;
            return finish();
          }
          if (seen) {
            res->moved = true;
            return finish();
          }
          // 00: no proof the gate moves (spec 5.2). Watch for an event; tick() ends the window, no frame of our own.
          watch_ = MoveWatch{};
          watch_.active = true;
          watch_.node = cu;
          watch_.until = bus_.now() + MOVED_WINDOW_MS;
          watch_.res = res;
          watch_.done = done;
        }, [this, cu] {
          // Motion events from the unit count once the SET left: one may come before the ACK, or with it in one input
          watch_ = MoveWatch{};
          watch_.early = true;
          watch_.node = cu;
        });
      },
      [done](const char *why) {
        GotoResult r;
        r.error = why;
        done(r);
      },
      now);
}

// ---------------- commands and events

namespace {
transport::Ticket refuse(const char *why, const transport::Callback &done) {
  Result r;
  r.event = Result::FAILED;
  r.error = why;
  if (done) done(r);
  return 0;
}
}  // namespace

// Fails closed: an unknown or empty list allows nothing but the exact Stop.
transport::Ticket CuClient::command(Addr cu, uint8_t cmd, transport::Callback done, uint32_t now) {
  if (cmd == 0x02) return stop(cu, std::move(done), now);
  if (!unicast(cu)) return refuse(NOT_UNICAST, done);
  const Bytes &list = known_(cu).commands;
  if (list.empty()) return refuse(NO_LIST, done);
  if (std::find(list.begin(), list.end(), cmd) == list.end()) return refuse(NOT_LISTED, done);
  const Bytes f = link::make_frame(cu, bus_.me(), link::DEP, run_command(SENDER_TOOL, cmd));
  return bus_.submit(Request::send(f), policy_, std::move(done), now);
}

transport::Ticket CuClient::stop(Addr cu, transport::Callback done, uint32_t now) {
  if (in_goto_) ops_.withdraw();  // a go_to whose SET has not left yet: nothing goes out
  if (!unicast(cu)) return refuse(NOT_UNICAST, done);
  const Bytes f = link::make_frame(cu, bus_.me(), link::DEP, run_command(SENDER_TOOL, 0x02));
  return bus_.submit(Request::send(f), reads_, std::move(done), now);
}

void CuClient::tap(char dir, const uint8_t *f, size_t n, uint32_t now) {
  if (dir != '<') return;
  View v{f, n};
  StateEvent e;
  MovementEvent m;
  if (parse_state_event(v, e)) {
    if (on_state) on_state(v.from(), e);
    // spec 7.1: 2/3 are the move, 6 (pre-flashing) is the manoeuvre starting on units that use it
    if (watch_.early && v.from().same_node(watch_.node) && (state_moving(e.state) || e.state == 6)) watch_.seen = true;
    if (watch_.active && v.from().same_node(watch_.node) && (state_moving(e.state) || e.state == 6)) {
      ops_.set_now(now);
      return finish_watch_(true);
    }
  } else if (parse_movement_event(v, m)) {
    if (on_movement) on_movement(v.from(), m);
    if (watch_.early && v.from().same_node(watch_.node)) watch_.seen = true;
    if (watch_.active && v.from().same_node(watch_.node)) {
      ops_.set_now(now);
      return finish_watch_(true);
    }
  }
}

}  // namespace bust4::roles
