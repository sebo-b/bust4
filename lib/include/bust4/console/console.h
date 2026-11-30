// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Gate Console service: the console's REST API (/console/api/), independent of any HTTP server. A request goes in, a
// JSON response comes out through a callback, at once or later (an exchange on the bus).
//
// Who owns what, which thread calls what:
// - The host owns the HTTP server, the bus (transport::Bus) and the roles it runs for itself, and implements Hub.
//   The console owns its own requests on that bus: a control-unit client of its own (role tool), the frame ring, the
//   heard-nodes list, service mode and the Stop signal. Its endpoints reach the bus only through Core, which puts every
//   frame they send through the Gate; Hub::bus() is reachable from Core and Gate only.
// - The HTTP task parses a request into a Request. A Stop (is_stop) is answered there at once by stop(), the only call
//   that is safe from any thread: it raises a signal that step() sends before the bus picks its next frame, so a Stop
//   never waits behind the host's request cap or queue.
// - Every other request goes to the thread that owns the bus, through a queue the host bounds by its in-flight cap
//   (over the cap the host answers busy() itself). handle() runs there and answers through the Reply; the host sends
//   the response from a thread that does not hold the bus.
// - tap() gets every frame the bus taps; step() runs once per bus step, before the bus picks its next frame.
// - The radio receiver has two clients on one bus: the host's own (its entities and actions) and the console's (Core),
//   each one operation at a time. They never run at once: the console starts no receiver operation while
//   Hub::receiver_busy() (409 receiver_busy), and the host holds its own while Console::receiver_busy().
// - The control unit has two clients the same way: the host's (its entities, boot and reconnect reads, writes from its
//   entities) and the console's (Core::cu()). The console starts no read job, register read or write while
//   Hub::cu_busy() (409 cu_busy); the host holds its reads and refuses its writes while Console::cu_busy(). Run commands
//   and the Stop are not operations: they never wait for either. What the console reads or writes of the control unit is
//   handed to the host (Hub::cu_status, cu_value, cu_position) for what it shows of the same registers; the console
//   never shows the host's data as its own.
// - Lifetime: a Console lives as long as its bus, the whole firmware run. Run commands and Stops go straight to the bus,
//   outside Core's cancellation list: destroying a Console with one of them pending is not supported.
// ESPHome: components/gate_console (HTTP task, a sender task) on the bust4 hub's bus task. Tests: tests/console_host.
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "bust4/console/settings.h"
#include "bust4/proto/records.h"
#include "bust4/roles/cu.h"
#include "bust4/roles/oxi.h"
#include "bust4/transport/bus.h"

namespace bust4::console {

using link::Addr;
using link::Bytes;

struct Request {
  bool post{false};
  std::string path;  // under /console/api/, without it: "info", "service", ...
  std::vector<std::pair<std::string, std::string>> args;  // decoded query arguments, in order
  // A POST's form body, decoded: the secrets, which never go in the URL, and ordinary arguments.
  std::vector<std::pair<std::string, std::string>> form;
  bool on_ap{false};  // came in on the device's own access point
  // Console::stops_now() when the host admitted it, if it stamped it: a run command, hold-to-run, go-to or raw send
  // admitted before a later Stop is refused when it runs.
  bool stamped{false};
  uint32_t stops{0};
  // An ordinary argument: from the query, else from the form body; "" when absent. Secrets: Console::secret_.
  bool has(const char *k) const;
  std::string arg(const char *k) const;
  bool in_query(const char *k) const;
  // a=1&b=x%20y: replaces args; '+' is a space.
  void parse_query(const std::string &query);
  // The same for a form body, into form.
  void parse_form(const std::string &body);
};

struct Response {
  int status{200};
  std::string type{"application/json"};
  std::string body;
};
using Reply = std::function<void(Response)>;

// A record of the receiver's remote memory as a list read found it (spec 6.3).
struct Stored {
  int slot{0};
  proto::Remote remote;
};

// What the console needs from the host besides the bus. Called on the thread that owns the bus only.
class Hub {
 public:
  virtual ~Hub() = default;
  // The bus speaks as the control unit, 00 03, for a bare receiver (role control_unit); else as a tool (role tool).
  virtual bool control_unit_role() const = 0;
  // The host lets frames out now: false while the control_unit role listens for a real control unit, and after it
  // heard one.
  virtual bool may_transmit() const = 0;
  // Role tool: the control unit the host itself found, if any.
  virtual bool control_unit(Addr &) const { return false; }
  virtual Addr receiver() const = 0;
  // The host's own receiver client has an operation running or waiting: the console starts none of its own then.
  virtual bool receiver_busy() const { return false; }
  // The name the host gives a record's function (its Mode I name, or a Mode II command's name), "" for none.
  virtual std::string remote_function(const proto::Remote &) const { return ""; }
  // The console read the whole remote list with no slot lost, or the configuration word (spec 6.6): what the host
  // shows may follow.
  virtual void remotes_read(const std::vector<Stored> &) {}
  virtual void receiver_word(uint16_t) {}
  // The console wrote to the remote memory: a list the host shows is stale, the host may read its own again.
  virtual void receiver_changed() {}
  // The console erased the receiver's keys or everything (spec 6.12): the configuration word the host shows may be
  // stale, the host may read it again.
  virtual void receiver_settings_changed() {}
  // Role tool: the host's own control-unit client has an operation running or waiting (its reads, a register write of
  // its own): the console starts none of its own then.
  virtual bool cu_busy() const { return false; }
  // The host's connection count to its control unit, bumped when the unit was lost or came back (it may be another
  // unit): a register the console read in another connection is not written.
  virtual uint32_t cu_generation() const { return 0; }
  // What the console read from or wrote to a control unit, for what the host shows of the same registers. value empty:
  // the value is not known now (a write went out and nothing was read back).
  virtual void cu_status(Addr, const roles::Status &) {}
  virtual void cu_value(Addr, uint8_t /*dev*/, uint8_t /*reg*/, int /*index*/, const Bytes & /*value*/) {}
  virtual void cu_position(Addr, const proto::Desc &, size_t /*index*/, const roles::Position &) {}

 private:
  friend class Core;
  friend class Gate;
  virtual transport::Bus &bus() = 0;
};

// The device's network, when the console owns it (gate_console manage_network); the host implements it. Called from
// the thread that owns the bus; the host makes each call safe against its own threads.
class Net {
 public:
  struct Seen {
    std::string ssid;
    int rssi{0};
    bool lock{false};  // needs a password
  };
  struct View {
    bool web_login{false};  // the LAN login is web_server's: none of the console's own
    bool button{false};     // a button on the unit can start the access point
    bool ap_active{false};
    int ap_clients{0};
    bool connected{false};
    std::string ssid;            // the saved network, "" none
    std::string ip;              // the station's address while connected
    uint32_t fallback_s{0};      // how long the network is missing before the fallback access point comes up
    bool store_failed{false};    // the last store of the settings failed: what was accepted lasts until a restart
    std::vector<Seen> networks;  // the last scan
  };
  enum class Change { AP_PASSWORD, FALLBACK, LOGIN, LANGUAGE };
  virtual ~Net() = default;
  virtual Settings &settings() = 0;
  virtual View view() const = 0;
  // A setting changed (settings() has it already): the host stores and applies it.
  virtual void changed(Change) = 0;
  // Validated: ssid rules::ssid_ok, psk rules::psk_ok. Tried, and saved only once it joined.
  virtual void save_wifi(const std::string &ssid, const std::string &psk) = 0;
  // Settings and Wi-Fi credentials erased, then a restart into the first boot.
  virtual void factory_reset() = 0;
};

// The bust4 release this console is built from, as lib/library.json names it (GET info: version; tests/test_api.py
// checks they agree).
inline constexpr const char *VERSION = "1.0.1";

// The station's connection as it is now, for the Device tab in every build.
struct Link {
  bool connected{false};
  std::string ssid, ip;
  int rssi{0};  // dBm, while connected
};

struct Options {
  std::string name;   // device name, shown in the header
  std::string build;  // firmware version and build kind, shown as received
  std::vector<std::string> languages{"en"};  // UI tables compiled in
  uint32_t service_ms{30u * 60u * 1000u};    // service mode ends after this long without a frame that needs it
  size_t ring{256};                          // frames kept for the bus view
  bool simulator{false};                     // the bus is a simulator: nothing here touches a gate
  Net *net{nullptr};                         // the network the console owns, if it does: the Device tab's
  std::function<Link()> link;                // called from handle(); unset: the Device tab shows no connection
};

// Refusal reasons of the console's policies (transport::Policy::check). Compare by pointer.
extern const char *const SERVICE_OFF;  // the frame needs service mode, which is off
extern const char *const BUS_CLOSED;   // the host lets no frame out now (Hub::may_transmit)

// The inner policy of the console's receiver client (Core::oxi()) for everything beyond reads: SETs of remote memory,
// learn mode, memory erase, the configuration word and the PIN (spec 6.3-6.6, 6.12), GETs of the PIN; never a write of
// the keys (0A/31-35).
const transport::Policy &receiver_writes();
// The inner policy of the console's control-unit client beyond reads: run commands and hold-to-run from the tool sender
// (spec 3.1, 3.3; the client sends only what the unit's 04/08 list has), and the register editor's SETs on any node:
// every register but those never_written() names (04/11 and 04/13, spec 9.1; 04/0F only in the shape cu/goto sends,
// spec 5.2; nothing of devices 00 and 0A: no descriptors, spec 4.5; the receiver's own client writes its registers).
const transport::Policy &cu_writes();
// Never written through the register editor, whatever a menu offers (cu.cpp).
bool never_written(uint8_t dev, uint8_t reg);

// Service mode (one per device): what a remote or a push button at the unit could do is free, everything else needs
// it. Ends by request or after timeout_ms in which no frame that needs it went out (requests, polling, free frames and
// frames refused or withdrawn before they went out do not count); that end is final until it is turned on again.
class Service {
 public:
  explicit Service(uint32_t timeout_ms) : timeout_(timeout_ms) {}
  bool on(uint32_t now) const;
  void set(bool on, uint32_t now);
  void touch(uint32_t now);  // the idle time starts again
  // The Gate's last decision: the frame it let through, if that frame needs service mode. The bus checks a frame
  // again right before it hands it out, with nothing in between, so the last decision is the frame's that goes out.
  void passed(const uint8_t *f, size_t n, bool needs);
  // A frame of ours went out (the bus's tap, '>'): the one the Gate last passed needing service mode restarts the
  // idle time.
  void sent(const uint8_t *f, size_t n, uint32_t now);
  uint32_t left_ms(uint32_t now) const;
  // Any thread, read only: on and not yet idle for timeout_ms (the bus thread may see its end a moment later).
  bool on_any_thread(uint32_t now) const { return on_.load() && now - last_.load() < timeout_; }
  uint32_t timeout_ms() const { return timeout_; }
  // nullptr when the frame is free without service mode: DMP INFO requests, GET requests of registers that are neither
  // read with side effects nor secret (spec 5.2, 6.5, 9.1), the exact Stop, the run commands 00-07 and 0B-1A from
  // the tool sender (spec 3.1, 3.2), and the SET that ends a receiver's learn mode (spec 6.4), so a learn session that
  // service mode no longer covers can still be ended. Everything else needs it, invalid frames included:
  // every SET (receiver memory, learn mode, flags and PIN too), hold-to-run (spec 3.3), the BlueBus photo commands
  // 1B and 1C and any code outside those ranges (spec 3.2), key frames and events (spec 3.6, 3.4).
  static const char *needs(const uint8_t *f, size_t n);

 private:
  uint32_t timeout_;
  // Atomic for on_any_thread(); every write is on the bus thread, last_ before on_
  mutable std::atomic<bool> on_{false};
  std::atomic<uint32_t> last_{0};
  link::Bytes armed_;
};

// The policy of every frame the console sends (Core attaches it): the host must let frames out, and service mode must
// be on where needs() says so (or for every frame, raw: the raw-send policy). Checked at submit and again when the bus
// hands the frame out, so turning service mode off, or its end, refuses a frame still waiting. A frame that needs
// service mode restarts its idle time once it went out (Service::passed, Service::sent), except a secret's GET (a read,
// such as the receiver's PIN) outside raw send.
class Gate : public transport::Policy {
 public:
  Gate(const transport::Policy &inner, Service &svc, Hub &hub, bool raw = false)
      : inner_(inner), svc_(svc), hub_(hub), raw_(raw) {}
  const char *check(const uint8_t *f, size_t n) const override;
  bool lifts_protected() const override { return raw_; }  // only the raw sender lifts the protected class

 private:
  const transport::Policy &inner_;
  Service &svc_;
  Hub &hub_;
  bool raw_;
};

// The console's only way onto the bus: every frame through the Gate, raw frames through the raw-send Gate, and what it
// left on the bus withdrawn when it goes.
class Core {
 public:
  Core(Hub &hub, Service &svc)
      : hub_(hub), svc_(svc), gate_(roles::read_only(), svc, hub), cu_gate_(cu_writes(), svc, hub) {}
  ~Core();
  Core(const Core &) = delete;
  Core &operator=(const Core &) = delete;
  uint32_t now() const { return hub_.bus().now(); }
  transport::Counters counters() const { return hub_.bus().counters(); }
  uint32_t stops() const { return hub_.bus().stops(); }  // any thread (Bus::stops)
  void enable_raw();  // raw.cpp
  // raw: through the raw-send Gate, refused when enable_raw() was not called.
  transport::Ticket submit(transport::Request r, transport::Callback cb, uint32_t now, bool raw = false);
  // The console's control-unit client, made on first use: its commands, writes, reads and Stops all pass the Gate;
  // beyond reads and the Stop only what cu_writes() allows.
  roles::CuClient &cu();
  bool has_cu() const { return cu_ != nullptr; }
  bool cu_idle() const { return !cu_ || cu_->idle(); }
  // Hold-to-run (spec 3.3), <tool> C1 <action> 64, through the Gate and cu_writes().
  transport::Ticket hold(Addr to, uint8_t action, transport::Callback cb, uint32_t now);
  // The console's receiver client (Hub::receiver()), made on first use, every frame through the Gate; beyond reads
  // only what receiver_writes() allows.
  roles::OxiClient &oxi();
  bool has_oxi() const { return oxi_ != nullptr; }
  // The receiver oxi() talks to from now on (before: Hub::receiver()); its client is made anew while it is idle.
  void rx_to(Addr a);
  bool oxi_idle() const { return !oxi_ || oxi_->idle(); }

 private:
  Hub &hub_;
  Service &svc_;
  transport::Ticket submit_(transport::Request r, const transport::Policy &p, transport::Callback cb, uint32_t now);
  Gate gate_, cu_gate_;
  std::unique_ptr<Gate> raw_;
  std::unique_ptr<roles::CuClient> cu_;
  std::unique_ptr<Gate> rx_gate_;
  std::unique_ptr<roles::OxiClient> oxi_;
  bool rx_set_{false};
  Addr rx_{};
  std::vector<transport::Ticket> mine_;
};

class Console {
 public:
  Console(Hub &hub, Options o);
  ~Console();
  Console(const Console &) = delete;
  Console &operator=(const Console &) = delete;

  // Raw send (POST raw): defined apart, so a host that never calls this links none of it.
  void enable_raw();

  // Thread that owns the bus.
  void handle(const Request &r, Reply reply, uint32_t now);
  void tap(char dir, const uint8_t *f, size_t n, uint32_t now);
  void step(uint32_t now);

  // A Stop is waiting to be taken or to go out: the host lets the bus hand it out before it runs other requests.
  bool stop_waiting() const { return stop_asked_ != stop_taken_ || !waiting_.empty(); }
  // The console's receiver client has an operation running or waiting: the host starts none of its own then.
  bool receiver_busy() const { return !core_.oxi_idle(); }
  // The console's control-unit client has an operation running or waiting: the host starts none of its own then.
  bool cu_busy() const { return !core_.cu_idle(); }

  // Any thread.
  // POST stop, or its alias POST cu/command with cmd=02 (spec 3.2): taken by stop(), never behind the cap or queue.
  static bool is_stop(const Request &r);
  // Service mode, for a decision the host makes outside the bus thread (a firmware upload: intake::claim_upload).
  bool service_on(uint32_t now) const { return svc_.on_any_thread(now); }
  // Stops asked so far, the console's and any other client's on the bus: the host stamps a request with it when it
  // admits one (Request::stops), and handle() refuses a motion request admitted before a later Stop. Our own Stop counts
  // once: asked here, then submitted under stop_mu_, so this never reads it half counted.
  uint32_t stops_now() const {
    std::lock_guard<std::mutex> l(stop_mu_);
    return stop_asked_.load() + core_.stops() - own_stops_;
  }
  Response stop();
  // The host's answer when its request cap is reached.
  static Response busy();
  static Response error(int status, const char *code, const std::string &text);

  struct CuState;  // internal (cu_state.h)

 private:
  struct Rec;
  struct Heard;
  using Handler = void (Console::*)(const Request &, Reply, uint32_t);
  void info_(const Request &, Reply, uint32_t);
  void service_(const Request &, Reply, uint32_t);
  void frames_(const Request &, Reply, uint32_t);
  void nodes_(const Request &, Reply, uint32_t);
  void scan_(const Request &, Reply, uint32_t);
  void scan_about_(std::shared_ptr<std::vector<Addr>> addrs, size_t i, size_t found, std::shared_ptr<Reply> out);
  void raw_(const Request &, Reply, uint32_t);  // raw.cpp
  // The receiver pages (receiver.cpp): the remote list and learning as jobs, removal, enable/disable, the
  // configuration word and the PIN.
  void remotes_(const Request &, Reply, uint32_t);
  void list_(const Request &, Reply, uint32_t);
  void learn_(const Request &, Reply, uint32_t);
  void cancel_(const Request &, Reply, uint32_t);
  void remove_(const Request &, Reply, uint32_t);
  void enable_(const Request &, Reply, uint32_t);
  void add_(const Request &, Reply, uint32_t);
  void edit_(const Request &, Reply, uint32_t);
  void erase_(const Request &, Reply, uint32_t);
  void receiver_(const Request &, Reply, uint32_t);
  void rx_read_(const Request &, Reply, uint32_t);
  void bit_(const Request &, Reply, uint32_t);
  void pin_(const Request &, Reply, uint32_t);
  // The control-unit pages (cu.cpp): status, commands, the menu and its registers, diagnostics, the dump.
  void cu_get_(const Request &, Reply, uint32_t);
  void cu_read_(const Request &, Reply, uint32_t);
  void cu_command_(const Request &, Reply, uint32_t);
  void cu_hold_(const Request &, Reply, uint32_t);
  void cu_goto_(const Request &, Reply, uint32_t);
  void menu_get_(const Request &, Reply, uint32_t);
  void menu_read_(const Request &, Reply, uint32_t);
  void section_(const Request &, Reply, uint32_t);
  void dump_read_(const Request &, Reply, uint32_t);
  void cu_cancel_(const Request &, Reply, uint32_t);
  void params_(const Request &, Reply, uint32_t);
  void param_set_(const Request &, Reply, uint32_t);
  void diag_get_(const Request &, Reply, uint32_t);
  void diag_read_(const Request &, Reply, uint32_t);
  void selftest_(const Request &, Reply, uint32_t);  // 04/DE, spec 5.2
  void psu_get_(const Request &, Reply, uint32_t);   // a power supply's registers, spec 5.3
  void psu_read_(const Request &, Reply, uint32_t);
  void dump_get_(const Request &, Reply, uint32_t);
  // The Device tab (net.cpp): what the console owns of the device's network, and its writes.
  void settings_get_(const Request &, Reply, uint32_t);
  void settings_set_(const Request &, Reply, uint32_t);
  std::string net_info_() const;
  // The control unit the pages talk to, its data reset when it changed; false (out: the response) when none may start
  // now: none known, the bus closed, a job or another operation of ours running, the host's own running.
  bool cu_ready_(Response &out, Addr &a, uint32_t now, bool op = true);
  bool op_refused_(const CuState &c, Response &out, uint32_t now) const;
  // The node a menu request names (addr, else the control unit) and what the pages read of it, reset when it changed;
  // nullptr (out: the response) when it is not known, or with op, when nothing may start now (as cu_ready_).
  CuState *menu_state_(const Request &r, Response &out, uint32_t now, bool op);
  // The same for a request that only shows: without addr the control unit's, whatever is known.
  CuState *menu_view_(const Request &r, Response &out, uint32_t now);
  bool cu_current_(uint32_t gen) const;
  bool current_(const CuState &c, uint32_t gen) const;
  // What the pages hold is from another connection count or another node than the host's current ones.
  bool cu_stale_() const;
  bool stale_(const CuState &c) const;
  void cu_seen_(Addr from, const proto::StateEvent *e, const proto::MovementEvent *m, uint32_t now);
  std::string cu_json_(uint32_t now) const;
  std::string menu_json_(const CuState &c, uint32_t now) const;
  std::string diag_json_(uint8_t reg, uint32_t now) const;
  // The node's menu: 00/10 with its profile, or a receiver's information menu 00/0F (spec 4.6, 6.1); done gets
  // the device its entries are registers of. op, if set, follows the operation on the bus.
  void read_menu_(CuState *c, std::function<void(const char *, const Bytes &, uint8_t)> done, roles::OpId *op, uint32_t now);
  void cu_job_(CuState &c, int section, bool dump, bool all, uint32_t now);
  void cu_job_next_(CuState *c);
  // Why no receiver operation may start now (a response to send), or false: free to start.
  bool rx_refused_(Response &out, uint32_t now, bool write) const;
  // The receiver a request names (addr, else the host's). change: a request that reads or writes makes it
  // the one shown, while nothing of ours runs on the other; else other is set when it is not the one shown. false
  // (out: the response) for an address that is no receiver heard, or a change refused.
  bool rx_pick_(const Request &r, Response &out, uint32_t now, bool change, bool *other = nullptr);
  // rx_pick_ with change after rx_refused_: a refused request leaves the pages as they are.
  bool rx_take_(const Request &r, Response &out, uint32_t now, bool write);
  Addr rx_addr_() const { return rx_picked_ ? rx_node_ : hub_.receiver(); }
  bool rx_own_() const { return rx_addr_().same_node(hub_.receiver()); }  // the host's: what is read goes to it
  bool row_(const Request &r, Response &out, int &slot, uint32_t &serial, uint32_t now) const;
  // key, cmd and counter of a typed record (spec 6.3, 6.7); false (out: the response) when they are none
  bool fields_(const Request &r, Response &out, uint32_t serial, uint8_t &key, uint8_t &cmd, uint16_t &counter, uint32_t now) const;
  // The receiver shown may still be in learn mode: a learn session's end was not confirmed (spec 6.4)
  bool learn_on_() const;
  std::vector<Addr> learn_on_list_;  // receivers whose last learn session ended without learn mode confirmed off
  struct RxState;
  std::string rx_json_(const RxState &x, Addr a, uint32_t now) const;
  Response rx_fail_(const char *err, uint32_t now) const;
  void slot_seen_(int slot, const Bytes &held, const Bytes &expected);
  void cancel_job_(bool learn_only = false);  // learn_only: a list read goes on
  std::string job_json_() const;
  struct Job;
  std::shared_ptr<Job> job_;  // the running or last remote-list or learn job
  std::vector<Stored> rows_;  // the records the last list read found, in slot order
  bool listed_{false};        // rows_ is a whole list (read to its end, no slot lost)
  struct RxState {
    bool read{false};  // the fields below hold what was last read or written
    uint16_t word{0xFFFF};
    bool has_pin{false};
    uint32_t pin{0};
    uint32_t at{0};
    bool pin_unknown{false};  // a PIN change ended uncertain: only a PIN read or a verified write clears it
    // As receiver/read last found them: whether the certificates and keys are set, never their values (spec 6.5), and
    // the radio code configuration (spec 6.13), -1 not read
    roles::KeyState certs[4]{}, keys[4]{};
    int coding{-1};
  } rx_;
  Addr rx_node_{};             // the receiver the pages show, once one was picked (rx_picked_)
  bool rx_picked_{false};
  std::vector<Addr> rx_unsure_;  // receivers left with a PIN change uncertain when the pages turned to another
  struct StopTo {
    Addr to;
    uint32_t n;  // the last Stop asked that this one covers
  };
  void stop_(Addr to, uint32_t n, uint32_t now);
  void owe_(Addr to, uint32_t n);
  void status_next_();
  void confirmed_(Addr unit, uint32_t n);
  // Any 04/01 read of a unit showing a state it does not move in confirms the Stops sent to it (spec 7.1).
  void status_seen_(Addr unit, const roles::Status &s);
  bool cu_addr_(Addr &a) const;
  roles::CuClient &cu_();
  std::string nodes_json_() const;
  // The profile a node answered WHO with (spec 4.5), 0A for the host's receiver, -1 not known.
  int type_of_(Addr a) const;
  uint32_t seen_(Addr a) const;  // changes when the node's WHO answer or identity does, or a scan misses it
  std::string reply_(const char *code, const std::string &fields, uint32_t now) const;
  static std::string open_(const char *code);
  void close_(std::string &body, uint32_t now) const;  // the service state and the closing brace
  Response fail_(int status, const char *code, const std::string &text, uint32_t now,
                 const std::string &fields = "") const;
  // A secret from the form body into v. False, answered 400 secret_in_query, when the URL carries it.
  bool secret_(const Request &r, const char *k, std::string &v, const Reply &reply, uint32_t now) const;
  Response bus_fail_(const char *err, uint32_t now) const;

  Hub &hub_;
  Options o_;
  Service svc_;
  Handler raw_handler_{nullptr};
  // The frame ring: every frame the bus tapped, with a sequence number for the bus view's cursor.
  std::vector<Rec> ring_;
  uint32_t head_{0};
  std::vector<Heard> heard_;  // nodes heard on the bus, newest last
  uint32_t seens_{0};  // the last Heard::seen given
  bool scanned_{false};
  bool scan_asked_{false};  // a scan was asked for since start
  Addr scan_cu_{};
  bool scan_found_cu_{false};
  // Stop: asked from any thread, taken and sent here.
  std::atomic<uint32_t> stop_asked_{0};
  uint32_t own_stops_{0};  // our Stops submitted to the bus (counted by stop_asked_ already), under stop_mu_
  mutable std::mutex stop_mu_;
  std::atomic<bool> cu_known_{false};
  uint32_t stop_taken_{0}, stop_sent_{0}, stop_stopped_{0};
  const char *stop_error_{nullptr};
  uint32_t stop_failed_{0};
  // Per control unit at most one Stop waiting to go out and one status read owed after it, and one read at a time,
  // whatever the rate Stops are asked at.
  std::vector<std::shared_ptr<StopTo>> waiting_;  // Stops queued, not out yet
  std::vector<StopTo> owed_;                      // status reads owed after a Stop
  bool status_wait_{false};
  // Per unit the last Stop sent to it and the last one it confirmed (a state not moving, from that unit). stop_stopped_
  // is the latest Stop number with every Stop up to it confirmed by its own unit.
  struct Unit {
    Addr to;
    uint32_t sent, stopped;
    uint32_t open;    // the first Stop sent to it since it last confirmed one
    uint32_t failed;  // a Stop to it that failed, no later one sent to it since (0 none): nothing up to it is confirmed
  };
  std::vector<Unit> units_;
  Unit &unit_(Addr to);
  void event_sender_(Addr from);
  bool stop_addr_(Addr &a) const;
  Addr ev_sender_{};  // the sender of state or movement events heard; ev_senders_ 2: more than one
  int ev_senders_{0};
  std::unique_ptr<CuState> cs_;  // what the control-unit pages read, and their job
  std::vector<std::unique_ptr<CuState>> devs_;  // the same for the other nodes' menus, one per node
  std::unique_ptr<CuState> blank_;  // what a view of a node without state shows
  Core core_;  // last: goes first, withdrawing its requests while the rest of the console is still there
};

}  // namespace bust4::console
