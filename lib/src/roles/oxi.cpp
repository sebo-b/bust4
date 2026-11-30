// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/roles/oxi.h"
#include <algorithm>
#include <cstring>
#include "bust4/proto/names.h"
#include "bust4/roles/cu.h"

namespace bust4::roles {

const char *const CHANGED = "the slot holds another remote now";
const char *const NOT_EMPTY = "the slot is not empty";
const char *const BAD_ERASE = "erase: 01 the stored remotes, 02 the remotes and the keys, FF everything (spec 6.12)";
const char *const NOT_ERASED = "slot 0 still holds a record: the erase did not complete in time (spec 6.12)";

using namespace proto;
using transport::Request;
using transport::Result;

namespace {
constexpr uint32_t REARM_MS = 10000;  // spec 6.4: repeat the SET every 10 s while learning
constexpr uint32_t ERASE_POLL_MS = 500, ERASE_CHECK_MS = 20000;  // slot 0 read after an erase: how often, how long
constexpr int LOST_SLOTS = 5;         // slots in a row without a reply that end a scan
constexpr uint8_t DISABLED = 0x80;    // record byte 2, the top bit of the serial (spec 9.5)
const char *const STOPPED_ANSWERING = "slots in a row got no reply or could not be sent";
const char *const SHORT_RECORD = "reply too short for a record";
const char *const NOT_STORED = "acknowledged, but the slot does not hold the record";
const char *const READBACK = "the change could not be verified by reading it back";
const char *const NOT_STOPPED = "could not stop learn mode: the receiver may stay in it until it times out";
const char *const NEVER_ARMED = "learn mode was never started: the request did not go out";
const char *const BAD_WORD = "the configuration word is not 2 bytes (spec 6.6)";

Bytes slot_bytes(int n) { return {uint8_t(n >> 8), uint8_t(n)}; }
Bytes word_bytes(uint16_t w) { return {uint8_t(w >> 8), uint8_t(w)}; }
}  // namespace

struct OxiClient::Learn {
  uint32_t t0{0}, last_arm{0}, duration{0};
  bool armed{false}, busy{false}, stopping{false}, sent_arm{false};
  bool live{false};  // an arm was acknowledged: reports count from here until the end begins
  LearnEnd end;
  std::function<void(const LearnReport &)> on_report;
  std::function<void(const LearnEnd &)> done;
};

struct OxiClient::EraseWait {
  uint32_t due{0}, until{0};
  bool busy{false};
  Erased res;
  std::function<void(const Erased &)> progress, done;
};

OxiClient::OxiClient(transport::Bus &bus, Addr receiver, const transport::Policy &policy, const transport::Policy &reads)
    : bus_(bus), rx_(receiver), policy_(policy), reads_(reads), ops_(bus) {}

void OxiClient::cancel(OpId id) { ops_.cancel(id); }

void OxiClient::write_(const Bytes &value, uint8_t reg, std::function<void(const Result &, bool sent)> cb) {
  if (rx_.a == 0xFF || (rx_.e & 0x7F) == 0x7F) {  // one receiver only: a broadcast or wildcard could reach several (spec 2.3)
    Result r;
    r.event = Result::FAILED;
    r.error = NOT_UNICAST;
    return cb(r, false);
  }
  ops_.submit(Request::write(rx_, 0x0A, reg, value), policy_, std::move(cb));
}

void OxiClient::get_(uint8_t reg, const transport::Policy &p, std::function<void(const Result &)> cb) {
  ops_.submit(Request::read(rx_, 0x0A, reg), p, [cb = std::move(cb)](const Result &r, bool) { cb(r); });
}

// ---------------- remote memory

void OxiClient::slot_(int n, std::function<void(const Slot &)> cb) {
  // slot_bytes of -1 or 65535 is FF FF, the first-free target (spec 6.3): never read, so never written back either
  if (n < 0 || n >= SLOT_COUNT) {
    Slot s;
    s.n = n;
    s.error = "no such slot";
    return cb(s);
  }
  ops_.submit(Request::read(rx_, 0x0A, 0x25, OP_GET, slot_bytes(n), 2), reads_, [n, cb](const Result &r, bool) {
    Slot s;
    s.n = n;
    s.status = r.status;
    if (r.event != Result::DONE) s.error = r.error;
    else if (r.status) s.error = REFUSED;
    else if (r.value.size() < 2 + 8) s.error = SHORT_RECORD;
    if (!s.error) {
      s.record.assign(r.value.begin() + 2, r.value.end());
      s.empty = slot_empty(s.record.data(), s.record.size());
      s.known_layout = parse_record(s.record.data(), s.record.size(), s.remote);
    }
    cb(s);
  });
}

OpId OxiClient::read_slot(int n, std::function<void(const Slot &)> done, uint32_t now) {
  return ops_.add(
      [this, n, done] {
        slot_(n, [this, done](const Slot &s) {
          done(s);
          ops_.done();
        });
      },
      [n, done](const char *why) {
        Slot s;
        s.n = n;
        s.error = why;
        done(s);
      },
      now);
}

OpId OxiClient::read_slots(int from, int to, std::function<void(const Slot &)> progress,
                           std::function<void(const SlotScan &)> done, uint32_t now, int empty_run) {
  return ops_.add(
      [this, from, to, progress, done, empty_run] {
        auto scan = std::make_shared<SlotScan>();
        auto lost = std::make_shared<int>(0), empties = std::make_shared<int>(0);
        // One slot per step, the next asked from the reply's callback; an end leaves at once, without walking the rest
        auto step = std::make_shared<std::function<void(int)>>();
        *step = [this, to, progress, done, empty_run, scan, lost, empties, w = std::weak_ptr<std::function<void(int)>>(step)](
                    int n) {
          if (n > to || scan->error || (empty_run > 0 && *empties >= empty_run) || ops_.cancelled()) {
            if (ops_.cancelled()) scan->error = transport::CANCELLED;
            done(*scan);
            return ops_.done();
          }
          scan->last = n;
          slot_(n, [progress, scan, lost, empties, self = w.lock(), n](const Slot &s) {
            const bool answered = s.error != transport::NO_REPLY && s.error != transport::BUS_BUSY;
            *lost = answered ? 0 : *lost + 1;
            // Nothing from the receiver or the line: a policy refused the read, or it was withdrawn. Every later slot
            // would end the same way.
            if (answered && s.error && s.error != REFUSED && s.error != SHORT_RECORD && s.error != transport::INTERRUPTED)
              scan->error = s.error;
            if (s.error) scan->unread++;
            else scan->read++;
            if (!s.error) *empties = !s.empty && s.known_layout ? 0 : *empties + 1;
            if (*lost >= LOST_SLOTS) {
              scan->stopped_at = s.n;
              scan->error = STOPPED_ANSWERING;
            }
            if (progress) progress(s);
            (*self)(n + 1);
          });
        };
        (*step)(from);
      },
      [done](const char *why) {
        SlotScan s;
        s.error = why;
        done(s);
      },
      now);
}

OpId OxiClient::store(const Bytes &record, uint16_t slot, std::function<void(const Written &)> done,
                      uint32_t now) {
  return ops_.add(
      [this, record, slot, done] {
        auto res = std::make_shared<Written>();
        auto finish = [this, res, done] {
          done(*res);
          ops_.done();
        };
        if (record.size() != 8 && record.size() != 10) res->error = "a record is 8 or 10 bytes";
        else if (slot != FIRST_FREE && slot >= SLOT_COUNT) res->error = "no such slot";
        if (res->error) return finish();
        Bytes wire = slot_bytes(slot);
        wire.insert(wire.end(), record.begin(), record.end());
        write_(wire, 0x25, [this, record, slot, res, finish](const Result &r, bool sent) {
          res->sent = sent;
          res->acked = r.event == Result::DONE;
          res->status = r.status;
          if (!res->acked) res->error = r.error;
          else if (r.status) res->error = REFUSED;  // memory full, or a slot it does not have
          // A refusal or a lost ACK is read back too (spec 4.3), as erase and enable; a first-free write names no slot
          if (!sent || slot == FIRST_FREE) return finish();
          each(
              ops_, size_t(slot), size_t(slot) + 1,
              [this, record, res](size_t s, Next next) {
                slot_(int(s), [record, res, next](const Slot &got) {
                  if (got.error) {
                    if (!res->error) res->error = READBACK;
                  } else {
                    res->read_back = res->error != nullptr;
                    if (res->read_back) res->after = got.record;
                    if (got.record.size() >= record.size() && !memcmp(got.record.data(), record.data(), record.size()))
                      res->slot = got.n;
                  }
                  next();
                });
              },
              [this, res, finish] {
                if (!res->error && res->slot < 0) res->error = ops_.cancelled() ? transport::CANCELLED : NOT_STORED;
                finish();
              });
        });
      },
      [done](const char *why) {
        Written w;
        w.error = why;
        done(w);
      },
      now);
}

// Why the slot just read is no base for a write to the record the caller named, or nullptr.
static const char *unfit(const Slot &s, int32_t serial) {
  constexpr uint32_t MASK = 0x7FFFFF;  // the serial without its top bit, the disable bit (spec 9.5)
  return s.error             ? s.error
         : s.empty           ? "slot is empty"
         : !s.known_layout   ? "not an 8- or 10-byte record (spec 6.3)"
         : serial >= 0 && (s.remote.serial & MASK) != (uint32_t(serial) & MASK) ? CHANGED
                                                                              : nullptr;
}

OpId OxiClient::erase(int n, int32_t serial, std::function<void(const Written &)> done, uint32_t now) {
  return ops_.add(
      [this, n, serial, done] {
        auto finish = [this, done](const Written &w) {
          done(w);
          ops_.done();
        };
        if (n < 0 || n >= SLOT_COUNT) {
          Written w;
          w.error = "no such slot";
          return finish(w);
        }
        slot_(n, [this, n, serial, finish](const Slot &s) {
          Written w;
          w.slot = n;
          w.record = s.record;
          w.error = unfit(s, serial);
          if (!w.error && ops_.cancelled()) w.error = transport::CANCELLED;
          if (w.error) return finish(w);
          Bytes wire = slot_bytes(n);
          wire.insert(wire.end(), s.record.size(), 0xFF);  // FF x the record's length (spec 6.3)
          write_(wire, 0x25, [this, n, w, finish](const Result &r, bool sent) mutable {
            w.sent = sent;
            w.acked = r.event == Result::DONE;
            w.status = r.status;
            w.changed = true;
            w.error = !w.acked ? r.error : r.status ? REFUSED : nullptr;
            readback_(n, w, [](const Slot &a) { return a.empty; }, finish);
          });
        });
      },
      [n, done](const char *why) {
        Written w;
        w.slot = n;
        w.error = why;
        done(w);
      },
      now);
}

// A slot write that went out: read the slot back. A refusal is no proof nothing changed (spec 4.3), an ACK no proof it
// applied, a lost ACK says nothing: what the slot holds now decides. An acknowledged write it does not show fails.
void OxiClient::readback_(int n, Written w, std::function<bool(const Slot &)> applied,
                          std::function<void(const Written &)> finish) {
  if (!w.sent) return finish(w);
  slot_(n, [w, applied, finish](const Slot &s) mutable {
    w.read_back = !s.error;
    w.after = s.record;
    if (!w.error && !(w.read_back && applied(s))) w.error = READBACK;
    finish(w);
  });
}

OpId OxiClient::rewrite_(int n, std::function<const char *(const Slot &, Bytes &)> build,
                         std::function<void(const Written &)> done, uint32_t now) {
  return ops_.add(
      [this, n, build, done] {
        auto finish = [this, done](const Written &w) {
          done(w);
          ops_.done();
        };
        if (n < 0 || n >= SLOT_COUNT) {
          Written w;
          w.error = "no such slot";
          return finish(w);
        }
        slot_(n, [this, n, build, finish](const Slot &s) {
          Written w;
          w.slot = n;
          w.record = s.record;
          w.error = s.error ? s.error : build(s, w.record);
          if (!w.error && ops_.cancelled()) w.error = transport::CANCELLED;
          if (w.error || w.record == s.record) return finish(w);
          Bytes wire = slot_bytes(n);
          wire.insert(wire.end(), w.record.begin(), w.record.end());
          write_(wire, 0x25, [this, n, w, finish](const Result &r, bool sent) mutable {
            w.sent = sent;
            w.acked = r.event == Result::DONE;
            w.status = r.status;
            w.changed = true;
            w.error = !w.acked ? r.error : r.status ? REFUSED : nullptr;
            const Bytes want = w.record;
            readback_(n, w, [want](const Slot &a) { return a.record == want; }, finish);
          });
        });
      },
      [n, done](const char *why) {
        Written w;
        w.slot = n;
        w.error = why;
        done(w);
      },
      now);
}

OpId OxiClient::set_enabled(int n, int32_t serial, bool on, std::function<void(const Written &)> done, uint32_t now) {
  return rewrite_(
      n,
      [serial, on](const Slot &s, Bytes &rec) {
        const char *why = unfit(s, serial);
        if (!why && bool(rec[2] & DISABLED) == on) rec[2] ^= DISABLED;
        return why;
      },
      std::move(done), now);
}

OpId OxiClient::store_empty(int n, const Bytes &record, std::function<void(const Written &)> done, uint32_t now) {
  return rewrite_(
      n,
      [record](const Slot &s, Bytes &rec) -> const char * {
        if (!s.empty) return NOT_EMPTY;
        if (s.record.size() != record.size()) return "the slot's records are of another length (spec 6.3)";
        if (slot_empty(record.data(), record.size())) return "the record would read as an empty slot";
        rec = record;
        return nullptr;
      },
      std::move(done), now);
}

OpId OxiClient::edit(int n, int32_t serial, uint8_t key, uint8_t cmd, uint16_t counter,
                     std::function<void(const Written &)> done, uint32_t now) {
  return rewrite_(
      n,
      [serial, key, cmd, counter](const Slot &s, Bytes &rec) -> const char * {
        if (const char *why = unfit(s, serial)) return why;
        if (remote_record(s.remote.serial & 0x7FFFFF, key, counter, cmd).empty())
          return "not a key and command the spec defines (spec 6.3, 6.7)";
        Remote m = s.remote;
        m.key = key;
        m.cmd = cmd;
        m.counter = counter;
        rec = make_record(m);
        return nullptr;
      },
      std::move(done), now);
}

Bytes remote_record(uint32_t serial, uint8_t key, uint16_t counter, uint8_t cmd) {
  // Mode I: key 0, command 0; Mode II: channel 1, 2, 3 (key 1, 2, 4) with command 1-15 (spec 6.3, 6.7)
  const bool mode2 = key == 1 || key == 2 || key == 4;
  if (serial > 0xFFFFFF || (key == 0 ? cmd != 0 : !mode2 || cmd < 1 || cmd > 15)) return {};
  Remote m;
  m.serial = serial;
  m.key = key;
  m.counter = counter;
  m.cmd = cmd;
  Bytes b = make_record(m);
  return slot_empty(b.data(), b.size()) ? Bytes{} : b;
}

Bytes record_from_learn(const LearnReport &r, uint8_t cmd) {
  return remote_record(r.serial, cmd ? r.key : 0, r.counter, cmd);  // Mode II keys: channel 1, 2, 3 (spec 6.3)
}

// ---------------- memory erase

OpId OxiClient::erase_memory(uint8_t what, std::function<void(const Erased &)> progress,
                             std::function<void(const Erased &)> done, uint32_t now) {
  return ops_.add(
      [this, what, progress, done] {
        auto w = std::make_shared<EraseWait>();
        w->progress = progress;
        w->done = done;
        if (!erase_value_ok(what)) {
          w->res.error = BAD_ERASE;
          done(w->res);
          return ops_.done();
        }
        write_({what}, 0x20, [this, what, w](const Result &r, bool sent) {
          w->res.sent = sent;
          w->res.acked = r.event == Result::DONE;
          w->res.status = r.status;
          w->res.error = !w->res.acked ? r.error : r.status ? REFUSED : nullptr;
          if (!sent) {
            w->done(w->res);
            return ops_.done();
          }
          // spec 6.12: neither an acknowledgement nor an error says what happened; slot 0 does
          w->due = ops_.now() + erase_wait_ms(what);
          w->until = w->due + ERASE_CHECK_MS;
          erase_ = w;
          if (w->progress) w->progress(w->res);
        });
      },
      [done](const char *why) {
        Erased e;
        e.error = why;
        done(e);
      },
      now);
}

void OxiClient::erase_step_(uint32_t now) {
  auto w = erase_;
  if (!w || w->busy) return;
  auto finish = [this, w] {
    erase_.reset();
    w->done(w->res);
    ops_.done();
  };
  if (ops_.cancelled()) {
    w->res.error = transport::CANCELLED;
    return finish();
  }
  if (int32_t(now - w->due) < 0) return;
  w->busy = true;
  slot_(0, [this, w, finish](const Slot &s) {
    w->busy = false;
    w->res.checks++;
    const uint32_t t = ops_.now();
    if (!s.error && s.empty) {
      w->res.empty = true;
      w->res.error = nullptr;
    } else if (int32_t(t - w->until) < 0 && !ops_.cancelled()) {
      w->due = t + ERASE_POLL_MS;
      if (w->progress) w->progress(w->res);
      return;
    } else if (ops_.cancelled()) {
      w->res.error = transport::CANCELLED;
    } else {
      w->res.error = s.error ? s.error : NOT_ERASED;  // what slot 0 says, not the reply (status keeps that)
    }
    if (w->progress) w->progress(w->res);
    finish();
  });
}

// ---------------- learn mode

OpId OxiClient::learn(uint32_t duration_ms, std::function<void(const LearnReport &)> on_report,
                      std::function<void(const LearnEnd &)> done, uint32_t now) {
  return ops_.add(
      [this, duration_ms, on_report, done] {
        learn_ = std::make_shared<Learn>();
        learn_->t0 = ops_.now();
        learn_->duration = duration_ms;
        learn_->on_report = on_report;
        learn_->done = done;
        learn_step_(ops_.now());
      },
      [done](const char *why) {
        LearnEnd e;
        e.error = why;  // never armed: nothing to undo
        done(e);
      },
      now);
}

// Arm or re-arm when due, end when the time is up or the session was cancelled.
void OxiClient::learn_step_(uint32_t now) {
  auto l = learn_;
  if (!l || l->stopping) return;
  const bool over = ops_.cancelled() || now - l->t0 >= l->duration;
  if (l->busy) {
    if (over) ops_.withdraw();  // an arm still waiting for the line is not sent after the end (its callback runs now)
    return;
  }
  if (over || l->end.error) return learn_stop_(0);
  if (l->armed && now - l->last_arm < REARM_MS) return;
  l->armed = true;
  l->busy = true;
  l->last_arm = now;
  write_({0x64}, 0x26, [this, l](const Result &r, bool sent) {
    l->busy = false;
    l->sent_arm |= sent;
    if (r.error == transport::CANCELLED && !sent) {}  // withdrawn at the end: not an error
    else if (r.event != Result::DONE) l->end.error = r.error;
    else if (r.status) l->end.error = REFUSED;
    else l->live = true;
    learn_step_(ops_.now());
  });
}

// SET 00 is the one write tried again: it only ever means "stop", and it has to get through. Never armed: nothing to
// stop.
void OxiClient::learn_stop_(int tries) {
  auto l = learn_;
  l->stopping = true;
  l->end.armed = l->sent_arm;
  if (!l->sent_arm) {
    if (!l->end.error) l->end.error = ops_.cancelled() ? transport::CANCELLED : NEVER_ARMED;
    learn_.reset();
    l->done(l->end);
    return ops_.done();
  }
  write_({0x00}, 0x26, [this, l, tries](const Result &r, bool) {
    l->end.stopped = r.event == Result::DONE && r.status == 0;  // a refusal is not "stopped"
    if (!l->end.stopped && tries + 1 < 3) return learn_stop_(tries + 1);
    if (!l->end.stopped) l->end.error = NOT_STOPPED;
    learn_.reset();
    l->done(l->end);
    ops_.done();
  });
}

void OxiClient::tick(uint32_t now) {
  ops_.set_now(now);
  learn_step_(now);
  erase_step_(now);
}

uint32_t OxiClient::next_deadline(uint32_t now) const {
  if (erase_ && !erase_->busy)
    return ops_.cancelled() ? now : now + std::min<uint32_t>(std::max<int32_t>(0, int32_t(erase_->due - now)), transport::MAX_WAIT_MS);
  if (!learn_ || learn_->stopping) return now + transport::MAX_WAIT_MS;
  if (ops_.cancelled() || !learn_->armed) return now;
  auto in = [now](uint32_t t) { return uint32_t(std::max<int32_t>(0, int32_t(t - now))); };
  const uint32_t end = in(learn_->t0 + learn_->duration);
  if (learn_->busy) return now + end;  // the end withdraws an arm still waiting
  return now + std::min({in(learn_->last_arm + REARM_MS), end, transport::MAX_WAIT_MS});
}

// A report counts only inside the session's window: after an arm was acknowledged, before its time is up, the session
// is cancelled or learn mode is being switched off; a late report never picks a remote.
void OxiClient::tap(char dir, const uint8_t *f, size_t n, uint32_t now) {
  LearnReport r;
  View v{f, n};
  const auto l = learn_;
  if (dir != '<' || !l || !l->on_report || !l->live || l->stopping || ops_.cancelled() || now - l->t0 >= l->duration)
    return;
  if (v.from().same_node(rx_) && parse_learn(v, r)) l->on_report(r);
}

// ---------------- configuration word, PIN

KeyState key_state(uint8_t reg, const uint8_t *v, size_t n) {
  if (!n) return KeyState::UNKNOWN;
  // spec 6.5: FF FF FF FF a certificate entry, FFFF the Altera key, 0000 the keys 33-35; anything else is a value
  const uint8_t unset = reg >= 0x33 && reg <= 0x35 ? 0x00 : 0xFF;
  return std::all_of(v, v + n, [unset](uint8_t b) { return b == unset; }) ? KeyState::UNSET : KeyState::SET;
}

OpId OxiClient::read_config(std::function<void(const Config &)> done, uint32_t now, ConfigRead what) {
  return ops_.add(
      [this, done, what] {
        // The word, then the PIN (spec 6.5, 6.6), the coding type (spec 6.13), the certificates and keys (spec 6.5). A GET
        // the policy refuses sends nothing and stays empty.
        static const uint8_t REGS[] = {0x40, 0x10, 0x41, 0x31, 0x32, 0x33, 0x34, 0x35};
        auto c = std::make_shared<Config>();
        each(
            ops_, 0, what == ConfigRead::WORD ? 1 : sizeof REGS,
            [this, c](size_t i, Next next) {
              get_(REGS[i], i == 0 || i == 2 ? reads_ : policy_, [c, i, next](const Result &r) {
                const bool ok = r.event == Result::DONE && r.status == 0;
                const Bytes &v = r.value;
                if (i == 0) {
                  if (ok && v.size() == 2) c->word = uint16_t(v[0] << 8 | v[1]);
                  else c->error = r.event != Result::DONE ? r.error : r.status ? REFUSED : BAD_WORD;
                } else if (i == 1) {
                  if (ok && v.size() == 4) {
                    c->has_pin = true;
                    c->pin = uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | uint32_t(v[3]);  // big-endian (spec 6.5)
                  }
                } else if (i == 2) {
                  if (ok && v.size() == 1) c->coding = v[0];
                } else if (ok && i == 3) {
                  if (v.size() == 16)
                    for (size_t k = 0; k < 4; k++) c->certs[k] = key_state(0x31, v.data() + 4 * k, 4);
                  else c->certs[0] = key_state(0x31, v.data(), v.size());
                } else if (ok) {
                  c->keys[i - 4] = key_state(REGS[i], v.data(), v.size());
                }
                next();
              });
            },
            [this, c, done] {
              if (ops_.cancelled() && !c->error) c->error = transport::CANCELLED;
              done(*c);
              ops_.done();
            });
      },
      [done](const char *why) {
        Config c;
        c.error = why;
        done(c);
      },
      now);
}

OpId OxiClient::set_config_bit(int bit, bool active, std::function<void(const ConfigWritten &)> done, uint32_t now) {
  return ops_.add(
      [this, bit, active, done] {
        auto res = std::make_shared<ConfigWritten>();
        auto finish = [this, res, done] {
          done(*res);
          ops_.done();
        };
        if (bit == 8) res->error = "bit 8 is PIN management: set it with the PIN";
        else if (bit < 0 || bit > 15 || !config_bit_name(uint8_t(bit))) res->error = "not a configuration bit (spec 6.6)";
        if (res->error) return finish();
        get_(0x40, reads_, [this, bit, active, res, finish](const Result &r) {
          if (r.event != Result::DONE || r.status || r.value.size() != 2) {
            res->error = r.event != Result::DONE ? r.error : r.status ? REFUSED : BAD_WORD;
            return finish();
          }
          if (ops_.cancelled()) {  // cancelled while the read was answered: no write built on it
            res->error = transport::CANCELLED;
            return finish();
          }
          uint16_t w = uint16_t(r.value[0] << 8 | r.value[1]);
          w = active ? w & ~(1u << bit) : w | (1u << bit);  // active low (spec 6.6)
          res->word = w;
          write_(word_bytes(w), 0x40, [this, res, finish](const Result &s, bool sent) {
            res->sent = sent;
            res->acked = s.event == Result::DONE;
            res->status = s.status;
            if (!res->acked) {
              res->error = s.error;
              if (!sent) return finish();  // sent, no ACK: read back as after a refusal
            }
            if (res->acked && s.status) res->error = REFUSED;  // read back all the same: no proof nothing changed (spec 4.3)
            get_(0x40, reads_, [res, finish](const Result &b) {
              if (b.event == Result::DONE && b.status == 0 && b.value.size() == 2) res->observed = b.value[0] << 8 | b.value[1];
              res->match = res->observed == res->word;
              if (!res->match && !res->error) res->error = READBACK;
              finish();
            });
          });
        });
      },
      [done](const char *why) {
        ConfigWritten c;
        c.error = why;
        done(c);
      },
      now);
}

OpId OxiClient::set_pin(uint32_t pin, bool confirmed, std::function<void(const PinWritten &)> done, uint32_t now) {
  return ops_.add(
      [this, pin, confirmed, done] {
        auto res = std::make_shared<PinWritten>();
        res->clear = pin == 0;
        auto finish = [this, res, done](const char *why) {
          if (!res->error) res->error = why;
          done(*res);
          ops_.done();
        };
        if (!confirmed) return finish(NEEDS_CONFIRM);
        const Bytes wire{uint8_t(pin >> 24), uint8_t(pin >> 16), uint8_t(pin >> 8), uint8_t(pin)};  // big-endian (spec 6.5)
        // Nothing is rolled back: a write after a failure would go over a link that just failed. A failure in the
        // first write is the device's or the line's own error (nothing changed); later ones say what is left.
        auto pin_step = [this, wire, res, finish](Next then) {
          write_(wire, 0x10, [this, wire, res, finish, then](const Result &r, bool sent) {
            res->sent = res->sent || sent;
            const char *why = res->flag_written ? "PIN management is off, but the PIN clear could not be verified"
                              : r.event != Result::DONE ? r.error
                                                        : REFUSED;
            if (r.event != Result::DONE && !sent) return finish(why);
            // refused, or sent with no ACK: read back, it may have taken the PIN all the same (spec 4.3)
            if (r.event != Result::DONE || r.status)
              return get_(0x10, policy_, [wire, res, finish, why](const Result &p) {
                res->pin_written = p.event == Result::DONE && p.status == 0 && p.value == wire;
                finish(why);
              });
            res->pin_written = true;
            if (res->flag_written) return then();  // a clear: the PIN is the last write, verify() reads it
            // A set: management goes on only once the PIN reads back as written
            get_(0x10, policy_, [wire, res, finish, then](const Result &p) {
              if (p.event != Result::DONE || p.status || p.value != wire)
                return finish("the PIN was acknowledged but does not read back: PIN management not turned on");
              then();
            });
          });
        };
        auto flag_step = [this, pin, res, finish](Next then) {
          get_(0x40, reads_, [this, pin, res, finish, then](const Result &g) {
            if (g.event != Result::DONE || g.status || g.value.size() != 2)
              return finish(res->pin_written ? "PIN stored, but the configuration word could not be read: PIN management "
                                               "not turned on"
                            : g.event != Result::DONE ? g.error
                            : g.status                ? REFUSED
                                                      : BAD_WORD);
            if (ops_.cancelled()) return finish(transport::CANCELLED);
            uint16_t w = uint16_t(g.value[0] << 8 | g.value[1]);
            w = pin ? w & ~(1u << 8) : w | (1u << 8);  // spec 6.5: enabling the PIN clears bit 8
            res->word = w;
            write_(word_bytes(w), 0x40, [this, res, finish, then](const Result &s, bool sent) {
              res->sent = res->sent || sent;
              const char *why = res->pin_written ? "PIN stored, but PIN management may not be on: read the receiver"
                                : s.event != Result::DONE ? s.error
                                                          : REFUSED;
              if (s.event != Result::DONE && !sent) return finish(why);
              // refused, or sent with no ACK: read back, it may have taken the word all the same (spec 4.3)
              if (s.event != Result::DONE || s.status)
                return get_(0x40, reads_, [res, finish, why](const Result &b) {
                  res->flag_written = b.event == Result::DONE && b.status == 0 && b.value == word_bytes(res->word);
                  finish(why);
                });
              res->flag_written = true;
              if (res->pin_written) return then();  // a set: the word is the last write, verify() reads it
              // A clear: the PIN is cleared only once PIN management reads back as off
              get_(0x40, reads_, [res, finish, then](const Result &b) {
                if (b.event != Result::DONE || b.status || b.value != word_bytes(res->word))
                  return finish("PIN management was acknowledged off but does not read back: the PIN clear was not sent");
                then();
              });
            });
          });
        };
        auto verify = [this, wire, res, finish] {
          get_(0x10, policy_, [this, wire, res, finish](const Result &p) {
            const bool pin_ok = p.event == Result::DONE && p.status == 0 && p.value == wire;
            get_(0x40, reads_, [res, finish, pin_ok](const Result &b) {
              res->verified = pin_ok && b.event == Result::DONE && b.status == 0 && b.value == word_bytes(res->word);
              finish(res->verified ? nullptr : READBACK);
            });
          });
        };
        // A set: the PIN, then management on. A clear: management off, then the PIN. Either way management is on only
        // while the PIN asked for is stored.
        if (pin) pin_step([flag_step, verify] { flag_step(verify); });
        else flag_step([pin_step, verify] { pin_step(verify); });
      },
      [done](const char *why) {
        PinWritten p;
        p.error = why;
        done(p);
      },
      now);
}

}  // namespace bust4::roles
