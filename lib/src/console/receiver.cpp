// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The receiver pages: the remote list, learning and the memory erase as jobs the page polls, removal, enable and
// disable, a record added from typed fields or edited, the configuration word and the PIN (spec 6.3-6.7, 6.12, 9.5).
// Every frame through Core's receiver client, so through the Gate. Not offered: 10-byte records from typed data (their
// model byte is UNKNOWN, spec 6.3), writes of the keys and certificates (0A/31-35).
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include "bust4/console/console.h"
#include "bust4/proto/names.h"
#include "json.h"

namespace bust4::console {

namespace J = json;
using roles::OpId;

namespace {
constexpr uint32_t LEARN_S_DEFAULT = 60, LEARN_S_MIN = 10, LEARN_S_MAX = 120;
constexpr size_t MAX_REPORTS = 8;           // remotes a learn session lists
constexpr size_t ROWS_PAGE = 32;            // rows per response: about 5 KB of JSON
constexpr uint32_t SERIAL_MASK = 0x7FFFFF;  // the top bit of the serial is the disable bit (spec 9.5)

std::string hex(uint32_t v, int digits) {
  char b[12];
  snprintf(b, sizeof b, "%0*X", digits, unsigned(v));
  return b;
}

// Six hex digits, the serial as the list shows it.
bool parse_serial(const std::string &s, uint32_t &out) {
  if (s.empty() || s.size() > 6 || !std::all_of(s.begin(), s.end(), [](char c) { return isxdigit(uint8_t(c)); }))
    return false;
  out = uint32_t(strtoul(s.c_str(), nullptr, 16));
  return true;
}

bool disabled(const proto::Remote &r) { return r.raw[2] & 0x80; }

// The list below, and a SET of 0A/20 only with one of the values spec 6.12 gives: what erase_memory sends
class RxWrites : public transport::AllowList {
 public:
  using AllowList::AllowList;
  const char *check(const uint8_t *f, size_t n) const override {
    if (const char *why = AllowList::check(f, n)) return why;
    const link::View v{f, n};
    if (proto::is_dmp(v) && proto::op(v) == proto::OP_SET && proto::dev(v) == 0x0A && proto::reg(v) == 0x20 &&
        (proto::off(v) != 0 || proto::data_len(v) != 1 || !roles::erase_value_ok(proto::data(v)[0])))
      return "not a memory erase spec 6.12 gives";
    return nullptr;
  }
};
}  // namespace

const transport::Policy &receiver_writes() {
  // Exactly the receiver operations the console offers (spec 6.3-6.6, 6.12): no write of 0A/31-35; their reads, which
  // the receiver client reduces to set or unset at once (roles::KeyState)
  static const RxWrites p({}, {{0x0A, 0x20}, {0x0A, 0x25}, {0x0A, 0x26}, {0x0A, 0x40}, {0x0A, 0x10}},
                          {{0x0A, 0x10}, {0x0A, 0x31}, {0x0A, 0x32}, {0x0A, 0x33}, {0x0A, 0x34}, {0x0A, 0x35}});
  return p;
}

struct Console::Job {
  enum Kind : uint8_t { LIST, LEARN, ERASE } kind{LIST};
  bool running{true};
  OpId id{OpId::NONE}, store{OpId::NONE};
  const char *code{nullptr};  // once over: done, partial, stored, timeout, cancelled, or an error's code
  std::string error;          // the text of an error code, or what a stored learn left behind
  const char *note{nullptr};  // learn: a code about the stored remote
  bool all{false};            // list: every slot, not only up to a run of empty ones
  bool listen{false};         // learn: every remote reported is listed, none stored (the page stores them afterwards)
  int at{-1}, read{0}, unread{0}, lost{0};  // list: the last slot asked for; slots read, not read, lost to the line
  uint8_t cmd{0};                           // learn: the Mode II command number, 0 for Mode I (spec 6.3, 6.7)
  uint8_t what{0};                          // erase: the value sent (spec 6.12)
  uint32_t ends{0};                         // learn: when learn mode times out; erase: when slot 0 is first read
  bool got{false}, cancelled{false}, learn_done{false}, storing{false};
  struct Seen {
    uint32_t serial;
    uint8_t key;
    uint16_t counter;
    bool stored;
  };
  std::vector<Seen> reports;  // learn: every remote reported, the one stored marked
};

// A receiver operation's failure: transport and console codes as everywhere, the receiver's own refusal (spec 4.3),
// a record that changed since the list, anything else "failed" with its text.
static const char *rx_code(const char *err, int &status) {
  if (err == roles::REFUSED) {
    status = 502;
    return "device_refused";
  }
  if (err == roles::CHANGED) {
    status = 409;
    return "changed";
  }
  if (err == roles::NOT_EMPTY) {
    status = 409;
    return "slot_used";
  }
  if (err == roles::NOT_ERASED) {
    status = 502;
    return "not_erased";
  }
  return err_code(err, status, "failed", 502);
}

Response Console::rx_fail_(const char *err, uint32_t now) const {
  int status = 0;
  const char *code = rx_code(err, status);
  return fail_(status, code, err ? err : "failed", now);
}

bool Console::rx_refused_(Response &out, uint32_t now, bool write) const {
  if (write && !svc_.on(now)) out = fail_(403, "service_off", SERVICE_OFF, now);
  else if (!hub_.may_transmit()) out = bus_fail_(BUS_CLOSED, now);
  else if (job_ && job_->running)
    out = fail_(409, "job_running", "a list read or learn session runs: wait for it or cancel it", now);
  else if (!core_.oxi_idle())
    out = fail_(409, "in_progress", "another receiver operation of the console is still running: try again", now);
  else if (hub_.receiver_busy())
    out = fail_(409, "receiver_busy", "the device's own receiver operation runs: try again in a moment", now);
  else return false;
  return true;
}

// A request that acts on the receiver addr names: the pages turn to it only once nothing refuses the request.
bool Console::rx_take_(const Request &r, Response &out, uint32_t now, bool write) {
  return rx_pick_(r, out, now, false) && !rx_refused_(out, now, write) && rx_pick_(r, out, now, true);
}

bool Console::rx_pick_(const Request &r, Response &out, uint32_t now, bool change, bool *other) {
  Addr a = hub_.receiver();
  if (r.has("addr") && !J::parse_addr(r.arg("addr"), a)) {
    out = fail_(400, "args", "addr: a receiver's address, four hex digits", now);
    return false;
  }
  if (!a.same_node(hub_.receiver()) && type_of_(a) != 0x0A) {  // WHO 0A (spec 4.5)
    out = fail_(409, "unknown_node", "no receiver heard at that address: scan the bus first", now);
    return false;
  }
  if (a.same_node(rx_addr_())) return true;
  if (!change) {
    if (other) *other = true;
    return true;
  }
  if ((job_ && job_->running) || !core_.oxi_idle()) {
    out = fail_(409, "in_progress", "the console works on another receiver: wait for it or cancel it", now);
    return false;
  }
  // What was read of the other one goes; a PIN change it left uncertain is remembered for when it is shown again
  if (rx_.pin_unknown && std::none_of(rx_unsure_.begin(), rx_unsure_.end(), [&](Addr x) { return x.same_node(rx_addr_()); }))
    rx_unsure_.push_back(rx_addr_());
  auto u = std::find_if(rx_unsure_.begin(), rx_unsure_.end(), [&](Addr x) { return x.same_node(a); });
  rx_ = {};
  rx_.pin_unknown = u != rx_unsure_.end();
  if (u != rx_unsure_.end()) rx_unsure_.erase(u);
  rows_.clear();
  listed_ = false;
  job_.reset();
  rx_node_ = a;
  rx_picked_ = true;
  core_.rx_to(a);
  return true;
}

// slot and serial name a record of the last list read (the slot range the receiver showed, spec 6.3).
bool Console::row_(const Request &r, Response &out, int &slot, uint32_t &serial, uint32_t now) const {
  uint32_t n = 0;
  if (!J::parse_uint(r.arg("slot"), roles::SLOT_COUNT - 1, n) || !parse_serial(r.arg("serial"), serial)) {
    out = fail_(400, "args", "slot: a slot number from the list; serial: its six hex digits", now);
    return false;
  }
  const bool listed = std::any_of(rows_.begin(), rows_.end(), [&](const Stored &s) {
    return s.slot == int(n) && (s.remote.serial & SERIAL_MASK) == (serial & SERIAL_MASK);
  });
  if (!listed) {
    out = fail_(409, "not_listed", "that remote is not in the last list read: read the list again", now);
    return false;
  }
  slot = int(n);
  return true;
}

std::string Console::job_json_() const {
  if (!job_) return "\"job\":null";
  const Job &j = *job_;
  std::string reports;
  for (const auto &s : j.reports)
    reports += (reports.empty() ? "{\"serial\":" : ",{\"serial\":") + J::q(hex(s.serial, 6)) + ",\"key\":" +
               J::num(s.key) + ",\"counter\":" + J::num(s.counter) + ",\"stored\":" + J::b(s.stored) + "}";
  const uint32_t now = core_.now();
  const char *kind = j.kind == Job::LIST ? "list" : j.kind == Job::LEARN ? "learn" : "erase";
  return "\"job\":{\"kind\":" + J::q(kind) + ",\"running\":" + J::b(j.running) +
         ",\"code\":" + J::q(j.code) + ",\"error\":" + (j.error.empty() ? "null" : J::q(j.error)) + ",\"note\":" +
         J::q(j.note) + ",\"all\":" + J::b(j.all) + ",\"listen\":" + J::b(j.listen) + ",\"at\":" + std::to_string(j.at) + ",\"read\":" +
         J::num(uint32_t(j.read)) + ",\"unread\":" + J::num(uint32_t(j.unread)) + ",\"lost\":" +
         J::num(uint32_t(j.lost)) + ",\"cmd\":" + J::num(j.cmd) + ",\"left_s\":" +
         J::num(j.running && j.kind != Job::LIST && int32_t(j.ends - now) > 0 ? (j.ends - now + 999) / 1000 : 0) +
         ",\"what\":" + (j.kind == Job::ERASE ? J::q(hex(j.what, 2)) : std::string("null")) + ",\"reports\":[" + reports +
         "]}";
}

// GET remotes?from_slot=: the last list read (rows so far while it runs), the rows from that slot on, at most ROWS_PAGE
// per response (next_slot: where the next page starts, null at the end; total: rows held), and the job. No bus
// traffic. By slot, so a change between two pages neither skips nor repeats a row.
void Console::remotes_(const Request &r, Reply reply, uint32_t now) {
  uint32_t from = 0;
  if (r.has("from_slot") && !J::parse_uint(r.arg("from_slot"), UINT32_MAX, from))
    return reply(fail_(400, "args", "from_slot: a slot number", now));
  Response out;
  bool other = false;
  if (!rx_pick_(r, out, now, false, &other)) return reply(out);
  Addr a = hub_.receiver();
  if (other && (!r.has("addr") || J::parse_addr(r.arg("addr"), a)))  // another receiver than the one shown: nothing read
    return reply({200, "application/json",
                  reply_("ok", "\"addr\":" + J::addr(a) + ",\"job\":null,\"listed\":false,\"busy\":" +
                                   J::b(hub_.receiver_busy()) + ",\"slots\":" + J::num(uint32_t(roles::SLOT_COUNT)) +
                                   ",\"total\":0,\"next_slot\":null,\"rows\":[]",
                         now)});
  std::string rows;
  auto it = std::find_if(rows_.begin(), rows_.end(), [from](const Stored &s) { return uint32_t(s.slot) >= from; });
  for (size_t k = 0; it != rows_.end() && k < ROWS_PAGE; ++it, k++) {
    const proto::Remote &m = it->remote;
    const std::string fn = hub_.remote_function(m);
    rows += (rows.empty() ? "{\"slot\":" : ",{\"slot\":") + J::num(uint32_t(it->slot)) + ",\"serial\":" +
            J::q(hex(m.serial & SERIAL_MASK, 6)) + ",\"disabled\":" + J::b(disabled(m)) + ",\"key\":" + J::num(m.key) +
            ",\"cmd\":" + J::num(m.cmd) + ",\"counter\":" + J::num(m.counter) + ",\"len\":" + J::num(m.len) +
            ",\"function\":" + (fn.empty() ? "null" : J::q(fn)) + "}";
  }
  // The host's names of the Mode II command numbers (spec 6.7), for the add and edit forms
  std::string cmds;
  for (uint8_t c = 1; c <= 15; c++) {
    proto::Remote m;
    m.key = 1;
    m.cmd = c;
    const std::string fn = hub_.remote_function(m);
    if (!fn.empty()) cmds += (cmds.empty() ? "{\"cmd\":" : ",{\"cmd\":") + J::num(c) + ",\"name\":" + J::q(fn) + "}";
  }
  reply({200, "application/json",
         reply_("ok",
                "\"addr\":" + J::addr(rx_addr_()) + "," + job_json_() + ",\"commands\":[" + cmds + "],\"listed\":" + J::b(listed_) + ",\"busy\":" + J::b(hub_.receiver_busy()) +
                    ",\"learn_on\":" + J::b(learn_on_()) +
                    ",\"slots\":" + J::num(uint32_t(roles::SLOT_COUNT)) + ",\"empty_run\":" + J::num(uint32_t(roles::LIST_EMPTY_RUN)) + ",\"total\":" + J::num(rows_.size()) +
                    ",\"next_slot\":" + (it == rows_.end() ? "null" : J::num(uint32_t(it->slot))) + ",\"rows\":[" +
                    rows + "]",
                now)});
}

// POST remotes/read[?all=1]: the list from slot 0 until LIST_EMPTY_RUN empty slots in a row, as the hub reads it, or
// every slot. A read: free. Only a list with no slot lost to the line counts as the list (listed, given to the host);
// a slot the receiver refuses is one it does not have (its slot count is UNKNOWN, spec 6.3).
void Console::list_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, false)) return reply(out);
  auto j = std::make_shared<Job>();
  j->all = r.arg("all") == "1";
  job_ = j;
  rows_.clear();
  listed_ = false;
  j->id = core_.oxi().read_slots(
      0, roles::SLOT_COUNT - 1,
      [this, j](const roles::Slot &s) {
        j->at = s.n;
        if (s.error) j->unread++;
        else j->read++;
        if (s.error && s.error != roles::REFUSED) j->lost++;
        if (job_ == j && !s.error && !s.empty && s.known_layout) rows_.push_back({s.n, s.remote});
      },
      [this, j](const roles::SlotScan &sc) {
        j->running = false;
        if (!sc.error && !j->lost) {
          j->code = "done";
          if (job_ == j) {
            listed_ = true;
            if (rx_own_()) hub_.remotes_read(rows_);
          }
        } else if (!sc.error) {
          j->code = "partial";
          j->error = std::to_string(j->lost) + " slots could not be read: the list may be incomplete";
        } else if (sc.stopped_at >= 0) {
          j->code = "no_reply";
          j->error = sc.error;
        } else {
          int status;
          j->code = rx_code(sc.error, status);
          j->error = sc.error;
        }
      },
      now, j->all ? 0 : roles::LIST_EMPTY_RUN);
  reply({200, "application/json", reply_("started", job_json_(), now)});
}

// POST remotes/learn: learn mode (spec 6.4) until the first unstored remote reports, the record built from the report
// stored in the first free slot (spec 6.3): Mode I for the whole remote (cmd 0), or the reported key in Mode II with
// command number cmd (spec 6.7). listen=1: learn mode for the whole time (or until cancelled), every remote reported
// listed and none stored; the page stores them afterwards (remotes/add). seconds: how long learn mode stays on.
// Service mode.
void Console::learn_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, true)) return reply(out);
  uint32_t cmd = 0, secs = LEARN_S_DEFAULT;
  const std::string listen = r.arg("listen");
  if ((r.has("cmd") && !J::parse_uint(r.arg("cmd"), 15, cmd)) ||
      (r.has("seconds") && (!J::parse_uint(r.arg("seconds"), LEARN_S_MAX, secs) || secs < LEARN_S_MIN)) ||
      (r.has("listen") && listen != "1" && listen != "0"))
    return reply(fail_(400, "args", "cmd: 0 (Mode I, the whole remote) or a Mode II command 1-15; seconds: 10-120; listen=1|0", now));
  auto j = std::make_shared<Job>();
  j->kind = Job::LEARN;
  j->cmd = uint8_t(cmd);
  j->listen = listen == "1";
  j->ends = now + secs * 1000;
  job_ = j;
  auto over = [j] {
    if (j->learn_done && !j->storing) j->running = false;
  };
  auto fail = [j](const char *err) {
    int status;
    j->code = rx_code(err, status);
    j->error = err ? err : "";
  };
  roles::OxiClient &rx = core_.oxi();
  auto pick = std::make_shared<proto::LearnReport>();  // the remote to store, once learn mode is off
  j->id = rx.learn(
      secs * 1000,
      [this, j, pick](const proto::LearnReport &rep) {
        auto seen = std::find_if(j->reports.begin(), j->reports.end(),
                                 [&](const Job::Seen &s) { return s.serial == rep.serial && s.key == rep.key; });
        if (seen != j->reports.end()) seen->counter = rep.counter;  // a later press: its counter is the one to store
        else if (j->reports.size() < MAX_REPORTS) j->reports.push_back({rep.serial, rep.key, rep.counter, false});
        if (j->listen || j->got || j->cancelled) return;
        j->got = true;
        *pick = rep;
        // A serial with its top bit set reads as disabled once stored (spec 9.5)
        if (rep.serial & ~SERIAL_MASK & 0xFFFFFF) j->note = "serial_top_bit";
        core_.oxi().cancel(j->id);  // learn mode ends now; the store waits for that
      },
      // Stored only once learn mode is confirmed off: a store under learn mode still on, or after a failed session,
      // would add a remote the user can no longer see being picked.
      [this, j, over, fail, pick, at = rx_addr_()](const roles::LearnEnd &e) {
        j->learn_done = true;
        // Whether the receiver may still be in learn mode: no store or edit until a session ends confirmed off
        if (e.armed) {
          auto it = std::find_if(learn_on_list_.begin(), learn_on_list_.end(), [&](Addr x) { return x.same_node(at); });
          if (!e.stopped && it == learn_on_list_.end()) learn_on_list_.push_back(at);
          if (e.stopped && it != learn_on_list_.end()) learn_on_list_.erase(it);
        }
        if (j->listen) {
          if (e.armed && !e.stopped) {
            j->code = "learn_on";
            j->error = e.error ? e.error : "the receiver did not confirm that learn mode ended";
          } else if (e.error && e.error != transport::CANCELLED) {
            fail(e.error);
          } else {
            j->code = !j->reports.empty() ? "heard" : j->cancelled ? "cancelled" : "timeout";
          }
          return over();
        }
        if (!j->got) {
          if (e.error && e.error != transport::CANCELLED) fail(e.error);
          else j->code = j->cancelled ? "cancelled" : "timeout";
          return over();
        }
        if (j->cancelled) {
          j->code = "cancelled";
          return over();
        }
        if (!e.stopped || e.error) {
          j->code = "not_stored";
          j->error = e.error ? e.error : "the receiver did not confirm that learn mode ended";
          return over();
        }
        const Bytes rec = roles::record_from_learn(*pick, j->cmd);
        if (rec.empty()) {
          j->code = "not_stored";
          j->error = "the receiver reported no single key 1, 2 or 3 (spec 6.3)";
          return over();
        }
        j->storing = true;
        const uint32_t serial = pick->serial;
        const uint8_t key = pick->key;
        j->store = core_.oxi().store(
            rec, roles::FIRST_FREE,
            [this, j, over, fail, serial, key](const roles::Written &w) {
              j->storing = false;
              if (w.error) {
                fail(w.error);
              } else {
                j->code = "stored";
                for (auto &s : j->reports)
                  if (s.serial == serial && s.key == key) s.stored = true;
              }
              if (w.sent) {  // it may have taken it, whatever the error: the list shown is no longer the whole list
                listed_ = false;
                if (rx_own_()) hub_.receiver_changed();
              }
              over();
            },
            core_.now());
        over();
      },
      now);
  reply({200, "application/json", reply_("started", job_json_(), now)});
}

// POST remotes/erase?what=01|02|FF&confirm=<what>: the receiver's memory erased (spec 6.12): 01 the stored remotes, 02
// the remotes and the keys, FF everything. Cannot be undone: confirm repeats what. One SET, then, whatever its reply,
// slot 0 read after the wait until it reads empty: a job the page polls (read: slot 0 reads so far; left_s: the wait
// before the first). The list shown goes at once. Service mode.
void Console::erase_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, true)) return reply(out);
  auto upper = [](std::string s) {
    for (char &c : s) c = char(toupper(uint8_t(c)));
    return s;
  };
  const std::string w = upper(r.arg("what"));
  const uint8_t what = w == "01" ? 0x01 : w == "02" ? 0x02 : w == "FF" ? 0xFF : 0x00;
  if (!roles::erase_value_ok(what))
    return reply(fail_(400, "args", "what: 01 the stored remotes, 02 the remotes and the keys, FF everything (spec 6.12)", now));
  if (upper(r.arg("confirm")) != w)
    return reply(fail_(400, "confirm", "an erase cannot be undone: confirm must repeat what", now));
  auto j = std::make_shared<Job>();
  j->kind = Job::ERASE;
  j->what = what;
  j->ends = now + roles::erase_wait_ms(what);
  job_ = j;
  rows_.clear();  // whatever the receiver does now, the list read before it is no longer its list
  listed_ = false;
  auto seen = [j](const roles::Erased &e) { j->read = e.checks; };
  j->id = core_.oxi().erase_memory(
      what, seen,
      [this, j, seen, what](const roles::Erased &e) {
        seen(e);
        j->running = false;
        if (e.sent && rx_own_()) hub_.receiver_changed();
        // 02 erases the keys, FF everything (spec 6.12), and whether the PIN survives is UNKNOWN: nothing read of the
        // receiver's settings holds now, the host's word included
        if (e.sent && what != 0x01) {
          rx_ = {};  // word, keys, coding type: unread
          rx_.pin_unknown = true;
          if (rx_own_()) hub_.receiver_settings_changed();
        }
        if (e.empty) {
          j->code = "erased";
        } else {
          int status;
          j->code = rx_code(e.error, status);
          j->error = e.error ? e.error : "";
        }
      },
      now);
  reply({200, "application/json", reply_("started", job_json_(), now)});
}

void Console::cancel_job_(bool learn_only) {
  if (!job_ || !job_->running || !core_.has_oxi() || (learn_only && job_->kind != Job::LEARN)) return;
  auto j = job_;
  j->cancelled = true;
  core_.oxi().cancel(j->id);
  if (j->store != OpId::NONE) core_.oxi().cancel(j->store);  // withdrawn if not sent yet; once sent, its outcome counts
}

// POST remotes/cancel: the running list read or learn session ends. Free: it only stops.
void Console::cancel_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  bool other = false;
  if (!rx_pick_(r, out, now, false, &other)) return reply(out);
  if (other) return reply({200, "application/json", reply_("idle", "\"job\":null", now)});
  const bool running = job_ && job_->running;
  cancel_job_();
  reply({200, "application/json", reply_(running ? "cancelled" : "idle", job_json_(), now)});
}

// POST remotes/remove?slot=&serial=: the slot read again inside the erase, erased only if it still holds that remote
// (spec 6.3).
void Console::remove_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  int slot = 0;
  uint32_t serial = 0;
  if (!rx_take_(r, out, now, true) || !row_(r, out, slot, serial, now)) return reply(out);
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.oxi().erase(
      slot, int32_t(serial),
      [this, rep, slot](const roles::Written &w) {
        if (w.sent && rx_own_()) hub_.receiver_changed();
        if (w.sent && w.error && !w.read_back) listed_ = false;  // went out, not read back: the row may be stale
        if (w.read_back) slot_seen_(slot, w.after, {});  // also refused (spec 4.3): the row follows what the slot holds
        if (w.error) return (*rep)(rx_fail_(w.error, core_.now()));
        (*rep)({200, "application/json", reply_("removed", "\"slot\":" + J::num(uint32_t(slot)), core_.now())});
      },
      now);
}

// A slot read back after a write (spec 6.3): empty, the row goes; the expected record or the row's own, the row follows
// it (a slot with no row gets one); anything else, the list shown is no longer the receiver's.
void Console::slot_seen_(int slot, const Bytes &held, const Bytes &expected) {
  auto row = std::find_if(rows_.begin(), rows_.end(), [slot](const Stored &x) { return x.slot == slot; });
  if (proto::slot_empty(held.data(), held.size())) {
    if (row != rows_.end()) rows_.erase(row);
    return;
  }
  proto::Remote m;
  const bool parsed = proto::parse_record(held.data(), held.size(), m);
  if (row == rows_.end()) {  // a record stored in an empty slot: the row comes in slot order
    if (parsed && held == expected)
      rows_.insert(std::find_if(rows_.begin(), rows_.end(), [slot](const Stored &x) { return x.slot > slot; }), {slot, m});
    else listed_ = false;
    return;
  }
  const bool known = held == expected || held == proto::make_record(row->remote);
  if (known && parsed) row->remote = m;
  else listed_ = false;
}

// POST remotes/enable?slot=&serial=&on=1|0: the disable bit flipped (spec 9.5), only if the record the write starts
// from still holds that remote.
void Console::enable_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  int slot = 0;
  uint32_t serial = 0;
  if (!rx_take_(r, out, now, true) || !row_(r, out, slot, serial, now)) return reply(out);
  const std::string on = r.arg("on");
  if (on != "1" && on != "0") return reply(fail_(400, "args", "on=1 enables, on=0 disables", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  const bool enable = on == "1";
  core_.oxi().set_enabled(
      slot, int32_t(serial), enable,
      [this, rep, slot, enable](const roles::Written &w) {
        if (w.sent && rx_own_()) hub_.receiver_changed();
        if (w.sent && w.error && !w.read_back) listed_ = false;  // went out, not read back: the row may be stale
        // what the read-back found, also after a refusal (spec 4.3); nothing to write: the record it started from
        if (w.read_back || !w.error) slot_seen_(slot, w.read_back ? w.after : w.record, w.record);
        if (w.error) return (*rep)(rx_fail_(w.error, core_.now()));
        const char *done = !w.changed ? "unchanged" : enable ? "enabled" : "disabled";
        (*rep)({200, "application/json", reply_(done, "\"slot\":" + J::num(uint32_t(slot)), core_.now())});
      },
      now);
}

bool Console::learn_on_() const {
  return std::any_of(learn_on_list_.begin(), learn_on_list_.end(), [&](Addr x) { return x.same_node(rx_addr_()); });
}

// A typed record's fields: key 0 (Mode I) with cmd 0, or key 1, 2, 4 (channel 1, 2, 3) with a Mode II command 1-15
// (spec 6.3, 6.7), counter 0-65535. Checked before anything is sent.
bool Console::fields_(const Request &r, Response &out, uint32_t serial, uint8_t &key, uint8_t &cmd, uint16_t &counter,
                      uint32_t now) const {
  uint32_t k = 0, c = 0, n = 0;
  if (!J::parse_uint(r.arg("key"), 15, k) || (r.has("cmd") && !J::parse_uint(r.arg("cmd"), 15, c)) ||
      !J::parse_uint(r.arg("counter"), 0xFFFF, n) || roles::remote_record(serial, uint8_t(k), uint16_t(n), uint8_t(c)).empty()) {
    out = fail_(400, "args",
                "key: 0 (Mode I, the whole remote, cmd 0) or 1, 2, 4 (channel 1, 2, 3, cmd 1-15); counter: 0-65535", now);
    return false;
  }
  key = uint8_t(k);
  cmd = uint8_t(c);
  counter = uint16_t(n);
  return true;
}

// POST remotes/add?serial=&key=&cmd=&counter=[&slot=]: a record built from typed fields (spec 6.3, 6.7), stored at the
// first free slot (spec 6.3), or at slot if that slot reads empty now (read first, read back). A serial with its top bit
// set is refused: it would read as disabled (spec 9.5). The receiver takes a counter that jumps forward (spec 6.3).
// Service mode.
void Console::add_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, true)) return reply(out);
  uint32_t serial = 0, slot = roles::FIRST_FREE;
  uint8_t key = 0, cmd = 0;
  uint16_t counter = 0;
  if (!parse_serial(r.arg("serial"), serial) || (serial & ~SERIAL_MASK))
    return reply(fail_(400, "args", "serial: six hex digits, at most 7FFFFF (the top bit is the disable bit, spec 9.5)", now));
  if (!fields_(r, out, serial, key, cmd, counter, now)) return reply(out);
  if (r.has("slot") && !J::parse_uint(r.arg("slot"), roles::SLOT_COUNT - 1, slot))
    return reply(fail_(400, "args", "slot: an empty slot's number, or none for the first free one", now));
  if (learn_on_())
    return reply(fail_(409, "learn_on", "learn mode was not confirmed off: run a learn session to its end first", now));
  // A receiver with 10-byte records needs their protocol and model bytes, not typed here (spec 6.3)
  if (slot == roles::FIRST_FREE && std::any_of(rows_.begin(), rows_.end(), [](const Stored &s) { return s.remote.len != 8; }))
    return reply(fail_(409, "record_len", "this receiver keeps 10-byte records: not stored from typed fields", now));
  const Bytes rec = roles::remote_record(serial, key, counter, cmd);
  auto rep = std::make_shared<Reply>(std::move(reply));
  auto done = [this, rep, rec, serial](const roles::Written &w) {
    if (w.sent && rx_own_()) hub_.receiver_changed();
    if (w.slot >= 0 && w.read_back) slot_seen_(w.slot, w.after, rec);
    else if (w.sent) listed_ = false;  // first free names no slot, or not read back: the list lacks it now
    if (!w.error && job_ && job_->kind == Job::LEARN)
      for (auto &s : job_->reports)
        if (s.serial == serial) s.stored = true;
    if (w.error) return (*rep)(rx_fail_(w.error, core_.now()));
    (*rep)({200, "application/json",
            reply_("stored", "\"slot\":" + (w.slot >= 0 ? J::num(uint32_t(w.slot)) : std::string("null")), core_.now())});
  };
  if (slot == roles::FIRST_FREE) core_.oxi().store(rec, roles::FIRST_FREE, done, now);
  else core_.oxi().store_empty(int(slot), rec, done, now);
}

// POST remotes/edit?slot=&serial=&key=&cmd=&counter=: a record of the last list read with its key, command and counter
// changed (spec 6.3, 6.7, 9.5): the slot read again first, written only if it still holds that remote, read back.
// Service mode.
void Console::edit_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  int slot = 0;
  uint32_t serial = 0;
  uint8_t key = 0, cmd = 0;
  uint16_t counter = 0;
  if (!rx_take_(r, out, now, true) || !row_(r, out, slot, serial, now) ||
      !fields_(r, out, serial & SERIAL_MASK, key, cmd, counter, now))
    return reply(out);
  if (learn_on_())
    return reply(fail_(409, "learn_on", "learn mode was not confirmed off: run a learn session to its end first", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.oxi().edit(
      slot, int32_t(serial), key, cmd, counter,
      [this, rep, slot](const roles::Written &w) {
        if (w.sent && rx_own_()) hub_.receiver_changed();
        if (w.sent && w.error && !w.read_back) listed_ = false;  // went out, not read back: the row may be stale
        if (w.read_back || !w.error) slot_seen_(slot, w.read_back ? w.after : w.record, w.record);
        if (w.error) return (*rep)(rx_fail_(w.error, core_.now()));
        (*rep)({200, "application/json", reply_(w.changed ? "edited" : "unchanged", "\"slot\":" + J::num(uint32_t(slot)), core_.now())});
      },
      now);
}

// The receiver's settings as last read or written: the configuration word (spec 6.6), each bit the spec names, and the
// PIN: its management bit always, its value only in service mode (a secret, spec 6.5).
std::string Console::rx_json_(const RxState &x, Addr a, uint32_t now) const {
  const std::string at = "\"addr\":" + J::addr(a) + ",";
  if (!x.read)
    return at + std::string("\"read\":false,\"word\":null,\"bits\":[],\"pin\":") +
           (x.pin_unknown ? "{\"managed\":null,\"value\":null,\"unknown\":true}" : "null");
  std::string bits;
  for (int b = 0; b < 16; b++)
    if (const char *name = proto::config_bit_name(uint8_t(b)))
      bits += (bits.empty() ? "{\"bit\":" : ",{\"bit\":") + J::num(uint32_t(b)) + ",\"name\":" + J::q(name) +
              ",\"active\":" + J::b(!(x.word & (1u << b))) + "}";
  const bool managed = !(x.word & (1u << 8));
  // spec 6.5: set or unset, never a value; unknown where no read got one (outside service mode, or no answer)
  auto state = [](roles::KeyState k) {
    return J::q(k == roles::KeyState::SET ? "set" : k == roles::KeyState::UNSET ? "unset" : "unknown");
  };
  std::string keys;
  // index 0 always; 1-3 only where the receiver answered them (a 4-byte answer holds index 0 alone, spec 6.5)
  for (int i = 0; i < 4; i++)
    if (!i || x.certs[i] != roles::KeyState::UNKNOWN || x.certs[0] == roles::KeyState::UNKNOWN)
      keys += std::string(keys.empty() ? "" : ",") + "{\"reg\":\"31\",\"index\":" + J::num(uint32_t(i)) + ",\"state\":" +
              state(x.certs[i]) + "}";
  for (int i = 0; i < 4; i++) {
    const char *name = proto::reg_name(0x0A, uint8_t(0x32 + i));
    keys += ",{\"reg\":" + J::q(hex(uint32_t(0x32 + i), 2)) + ",\"name\":" + J::q(name ? name : "") + ",\"state\":" +
            state(x.keys[i]) + "}";
  }
  // spec 6.13: active low; bit 7 set, undefined; bits 4, 5, 6 cleared: Flo, FloR, HCS. 00, what OXILR reads, does not
  // show that the receiver implements the register: not decoded
  std::string coding = "null";
  if (x.coding == 0) {
    coding = "{\"hex\":\"00\",\"decoded\":false}";
  } else if (x.coding > 0) {
    std::string types;
    const char *const NAMES[] = {"Flo", "FloR", "HCS"};
    for (int b = 0; b < 3; b++)
      if (!(x.coding & (0x10 << b))) types += std::string(types.empty() ? "" : ",") + J::q(NAMES[b]);
    const bool defined = !(x.coding & 0x80);
    coding = "{\"hex\":" + J::q(hex(uint32_t(x.coding), 2)) + ",\"decoded\":true,\"defined\":" + J::b(defined) + ",\"types\":[" +
             (defined ? types : "") + "]}";
  }
  return at + "\"read\":true,\"age_s\":" + J::num((now - x.at) / 1000) + ",\"word\":" + J::q(hex(x.word, 4)) +
         ",\"bits\":[" + bits + "],\"pin\":{\"managed\":" + J::b(managed) + ",\"value\":" +
         (x.has_pin && svc_.on(now) ? J::num(x.pin) : "null") + ",\"unknown\":" + J::b(x.pin_unknown) + "},\"keys\":[" +
         keys + "],\"coding\":" + coding;
}

// GET receiver: the settings as last read or written. No bus traffic: POST receiver/read reads them.
void Console::receiver_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  bool other = false;
  if (!rx_pick_(r, out, now, false, &other)) return reply(out);
  Addr a = other ? hub_.receiver() : rx_addr_();
  RxState blank;
  if (other) {  // another receiver than the one shown: nothing read of it, a PIN change it left uncertain still said
    if (r.has("addr")) J::parse_addr(r.arg("addr"), a);
    blank.pin_unknown = std::any_of(rx_unsure_.begin(), rx_unsure_.end(), [&](Addr x) { return x.same_node(a); });
  }
  reply({200, "application/json", reply_("ok", rx_json_(other ? blank : rx_, a, now), now)});
}

// POST receiver/read: the word, and in service mode the PIN. A read: free.
void Console::rx_read_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, false)) return reply(out);
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.oxi().read_config(
      [this, rep](const roles::Config &c) {
        const uint32_t t = core_.now();
        if (c.error) return (*rep)(rx_fail_(c.error, t));
        rx_.read = true;
        rx_.word = c.word;
        rx_.at = t;
        rx_.has_pin = c.has_pin;
        rx_.pin = c.pin;
        if (c.has_pin) rx_.pin_unknown = false;  // only a PIN read clears it
        std::copy(std::begin(c.certs), std::end(c.certs), rx_.certs);
        std::copy(std::begin(c.keys), std::end(c.keys), rx_.keys);
        rx_.coding = c.coding;
        if (rx_own_()) hub_.receiver_word(c.word);
        (*rep)({200, "application/json", reply_("ok", rx_json_(rx_, rx_addr_(), t), t)});
      },
      now, roles::ConfigRead::WORD_PIN);
}

// POST receiver/bit?bit=&on=1|0: one bit the spec names, bit 8 (the PIN's) excepted: read, change, write, read back
// (spec 6.6). Service mode.
void Console::bit_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, true)) return reply(out);
  uint32_t bit = 0;
  const std::string on = r.arg("on");
  if (!J::parse_uint(r.arg("bit"), 15, bit) || !proto::config_bit_name(uint8_t(bit)) || bit == 8 ||
      (on != "1" && on != "0"))
    return reply(fail_(400, "args", "bit: a configuration bit the spec names, not 8 (the PIN sets it); on=1|0", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.oxi().set_config_bit(
      int(bit), on == "1",
      [this, rep](const roles::ConfigWritten &w) {
        const uint32_t t = core_.now();
        if (w.observed >= 0) {
          rx_.read = true;
          rx_.word = uint16_t(w.observed);
          rx_.at = t;
          if (rx_own_()) hub_.receiver_word(uint16_t(w.observed));
        } else if (w.sent) {
          rx_.read = false;  // written, not read back: unknown now
        }
        if (w.error) return (*rep)(rx_fail_(w.error, t));
        (*rep)({200, "application/json", reply_("set", "\"written\":" + J::q(hex(w.word, 4)) + "," + rx_json_(rx_, rx_addr_(), t), t)});
      },
      now);
}

// POST receiver/pin, a form body value=&value2= sets the PIN (spec 6.5), typed twice; value=0 with confirm=clear in
// the query clears it. Its management bit follows, both read back. A set PIN locks the receiver's own button and tools
// out unless the PIN is known. Service mode.
void Console::pin_(const Request &r, Reply reply, uint32_t now) {
  Response out;
  if (!rx_take_(r, out, now, true)) return reply(out);
  std::string value, value2;
  if (!secret_(r, "value", value, reply, now) || !secret_(r, "value2", value2, reply, now)) return;
  uint32_t pin = 0;
  if (!J::parse_uint(value, UINT32_MAX, pin))
    return reply(fail_(400, "args", "value: the PIN, 0-4294967295; 0 clears it", now));
  // The confirmation names what it confirms: a PIN typed twice, or the word clear
  uint32_t again = 0;
  if (pin && (!J::parse_uint(value2, UINT32_MAX, again) || again != pin))
    return reply(fail_(400, "confirm", "a set PIN locks the receiver's button and tools: value2 must repeat value", now));
  if (!pin && r.arg("confirm") != "clear")
    return reply(fail_(400, "confirm", "clearing the PIN needs confirm=clear", now));
  auto rep = std::make_shared<Reply>(std::move(reply));
  core_.oxi().set_pin(
      pin, true,
      [this, rep, pin](const roles::PinWritten &p) {
        const uint32_t t = core_.now();
        if (p.verified) {
          rx_.read = rx_.has_pin = true;  // the keys and coding type as read before: a PIN write leaves them
          rx_.word = p.word;
          rx_.pin = pin;
          rx_.at = t;
          rx_.pin_unknown = false;
          if (rx_own_()) hub_.receiver_word(p.word);
        } else if (p.pin_written || p.flag_written || p.sent) {
          // The outcome is uncertain: neither the word nor the PIN is known until the receiver is read again (a word
          // read back by a configuration bit does not bring the PIN back)
          rx_.read = false;
          rx_.has_pin = false;
          rx_.pin_unknown = true;
        }
        if (p.error && (p.pin_written || p.flag_written))  // a later step failed: nothing rolled back
          return (*rep)(fail_(502, p.clear ? "pin_clear_partial" : "pin_partial", p.error, t));
        if (p.error) return (*rep)(rx_fail_(p.error, t));
        (*rep)({200, "application/json",
                reply_(pin ? "pin_set" : "pin_cleared", "\"written\":" + J::q(hex(p.word, 4)) + "," + rx_json_(rx_, rx_addr_(), t), t)});
      },
      now);
}

}  // namespace bust4::console
