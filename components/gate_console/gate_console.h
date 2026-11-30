// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Gate Console: the technician's web UI and REST API under /console/, the HTTP side of the library's console service
// (bust4/console/console.h) on the bust4 hub's bus.
//
// Threads. The HTTP task (canHandle, handleRequest) checks the login, parses a request and either answers it at once
// (a Stop, errors, ping) or takes it asynchronously (httpd_req_async_handler_begin) and queues it for the hub's bus
// task, at most GATE_CONSOLE_IN_FLIGHT at a time (503 beyond: the queue cannot grow). The decisions themselves (claim,
// route, cap, login throttle, Host check) are bust4/console/intake.h, shared with the host test server. The bus task (bus_step, a
// BusUser hook) runs the console on the queued requests; their responses, and the page, are sent by this component's
// sender task, so neither the HTTP task nor the bus task ever waits for a slow client.
//
// Standalone (manage_network): the console owns the network (Device tab, access point rules: settings.h, Network
// below). Without web_server every GET outside /console/ is redirected to the console, so this handler, added first,
// shadows every GET handler added after it: captive_portal's page, /config.json and /wifisave, and its catch-all for
// connectivity checks. With web_server it claims only, besides /console/: GET /wifisave and /config.json (captive_portal's
// form and network list, which have no login), and while the captive portal runs a GET that came in on the access point
// for / or under a name not this device's (a phone's connectivity check: it lands in the console). Everything else is
// web_server's, except while the portal runs where captive_portal's catch-all comes first (it was added before
// web_server's handler when the portal started at boot): its page then shows instead of web_server's. POST /update is
// claimed and its reading side closed before any body byte (the console owns updates: POST /console/api/ota, the raw
// image, in service mode).
//
// Host check: standalone, a POST must name the AP or station address or <name>.local; a build without any login
// (guest or plain without auth:) takes only requests to an IP literal or <name>.local. A build with a login relies on
// it (the browser has no credentials for a name an attacker's DNS answers), so reverse proxies keep working.
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "esphome/core/defines.h"
#include "esphome/core/component.h"
#include "esphome/components/bust4/bust4.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include <bust4/console/console.h>
#include <bust4/console/intake.h>
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
#include <bust4/console/button.h>
#include <bust4/console/settings.h>
#include "esphome/core/gpio.h"
#include "esphome/core/preferences.h"
#include "esphome/components/wifi/wifi_component.h"
#ifdef USE_OUTPUT  // a status LED given as an ESPHome output (a pin needs only gpio.h)
#include "esphome/components/output/binary_output.h"
#endif
#ifndef USE_WEBSERVER_OTA
#error "manage_network needs ota.web_server (captive_portal loads it): its backend and the request's end callback"
#endif
#include "esphome/components/ota/ota_backend_factory.h"
#endif

namespace esphome::gate_console {

// A request came in on the access point when the socket's local address is the AP's own and the peer is on the AP's
// subnet, which the station's subnet does not overlap. Addresses in host byte order; 0 = interface down. A peer that
// forges a source address on the AP's subnet is not caught here: replies to it leave through the AP.
constexpr bool on_ap(uint32_t local, uint32_t peer, uint32_t ap_ip, uint32_t ap_mask, uint32_t sta_ip,
                     uint32_t sta_mask) {
  const uint32_t both = ap_mask & sta_mask;
  return ap_ip != 0 && ap_mask != 0 && local == ap_ip && (peer & ap_mask) == (ap_ip & ap_mask) &&
         (sta_ip == 0 || (sta_ip & both) != (ap_ip & both));
}

class GateConsole : public Component, public AsyncWebHandler, public bust4::BusUser {
 public:
  GateConsole(web_server_base::WebServerBase *base, bust4::Bust4 *hub) : base_(base), hub_(hub), link_(hub) {}
  // Codegen: the page (gzip), the UI languages built in.
  void set_page(const uint8_t *gz, size_t len) {
    this->page_ = gz;
    this->page_len_ = len;
  }
  void add_language(const char *lang) { this->languages_.emplace_back(lang); }

  void setup() override;
  void dump_config() override;
  // Before wifi and captive_portal: the server tries handlers in the order they were added, the first that accepts
  // a request gets it.
  float get_setup_priority() const override { return setup_priority::WIFI + 2.0f; }

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // The firmware upload's body (POST /console/api/ota, claimed by canHandle only in service mode), on the HTTP task.
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;
#endif
  bool isRequestHandlerTrivial() const override { return false; }

  // The hub's bus task.
  void bus_tap(char dir, const uint8_t *f, size_t n, uint32_t now) override;
  void bus_step(uint32_t now) override;
  bool bus_receiver_busy() const override {
    auto *c = this->ready_.load();
    return c != nullptr && c->receiver_busy();
  }
  bool bus_cu_busy() const override {
    auto *c = this->ready_.load();
    return c != nullptr && c->cu_busy();
  }

#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // Codegen: the initial LAN login (gate_console: auth:, or web_server's), copied. An empty username, a missing
  // password or a pair the server cannot check (255 bytes or more) is ignored: no login means the console is not
  // served on the LAN. The Device tab may replace it at runtime (not with web_server, whose login it is).
  void set_lan_login(const char *username, const char *password);
  // Codegen: wifi's ap_timeout, how long the network is missing before the fallback access point comes up when
  // fallback is on.
  void set_fallback_timeout(uint32_t ms) { this->fallback_ms_ = ms; }
  // A button on the unit can start the temporary access point (the banner then reminds of the default password).
  void set_has_button(bool b) { this->has_button_ = b; }
  // Codegen: the button and the status LED (a pin, or an output for the LED). The hold table is
  // bust4/console/button.h; a button held while the unit starts is ignored until it is released.
  void set_button(GPIOPin *p) {
    this->button_pin_ = p;
    this->set_has_button(true);
  }
  void set_status_pin(GPIOPin *p) { this->status_pin_ = p; }
#ifdef USE_OUTPUT
  void set_status_output(output::BinaryOutput *o) { this->status_out_ = o; }
#endif
  void loop() override;
  // Main loop only. The temporary access point (a button): up now, with the current password, even with fallback off
  // or a network connected, until 15 minutes after its last client left.
  void start_temporary_ap();
  // Main loop only. Erases every stored setting, the Wi-Fi credentials included, and restarts into the first boot.
  void factory_reset();
  // The access point now, next to a connected station, and off again (wifi's own calls, reached by the accessor).
  void start_ap();
  void stop_ap();
  // Stations joined to the access point.
  int ap_clients() const;
  // The request's socket is on the access point (on_ap() above, with the live interface addresses), and the access
  // point has a password; false on an open one.
  bool arrived_on_ap(AsyncWebServerRequest *request) const;
#endif

 protected:
  // The hub as the console sees it; the bus task only.
  class Link : public ::bust4::console::Hub {
   public:
    explicit Link(bust4::Bust4 *hub) : hub_(hub) {}
    ::bust4::transport::Bus &bus() override { return this->hub_->bus(); }
    bool control_unit_role() const override { return this->hub_->control_unit_role(); }
    bool may_transmit() const override { return this->hub_->may_transmit(); }
    bool control_unit(::bust4::link::Addr &a) const override { return this->hub_->control_unit_address(a); }
    ::bust4::link::Addr receiver() const override { return this->hub_->receiver_address(); }
    bool receiver_busy() const override { return this->hub_->receiver_busy(); }
    std::string remote_function(const ::bust4::proto::Remote &r) const override { return this->hub_->remote_function(r); }
    void remotes_read(const std::vector<::bust4::console::Stored> &rows) override {
      std::vector<bust4::RemoteSlot> out;
      for (const auto &s : rows)
        out.push_back({s.slot, s.remote});
      this->hub_->remotes_read(std::move(out));
    }
    void receiver_word(uint16_t word) override { this->hub_->receiver_word(word); }
    void receiver_changed() override { this->hub_->receiver_changed(); }
    void receiver_settings_changed() override { this->hub_->receiver_settings_changed(); }
    bool cu_busy() const override { return this->hub_->cu_busy(); }
    uint32_t cu_generation() const override { return this->hub_->cu_generation(); }
    void cu_status(::bust4::link::Addr a, const ::bust4::roles::Status &s) override { this->hub_->cu_seen_status(a, s); }
    void cu_value(::bust4::link::Addr a, uint8_t dev, uint8_t reg, int index, const ::bust4::link::Bytes &v) override {
      this->hub_->cu_seen_value(a, dev, reg, index, v);
    }
    void cu_position(::bust4::link::Addr a, const ::bust4::proto::Desc &d, size_t i,
                     const ::bust4::roles::Position &p) override {
      this->hub_->cu_seen_position(a, d, i, p);
    }

   private:
    bust4::Bust4 *hub_;
  };
  struct Job {
    ::bust4::console::Request req;
    httpd_req_t *copy;
  };
  struct Out {
    httpd_req_t *copy;
    ::bust4::console::Response resp;
    bool page;  // the page, not resp
  };
  void api_(AsyncWebServerRequest *request, const StringRef &url, bool post);
  void serve_page_(AsyncWebServerRequest *request);
  // The request kept for an answer from another task once the cap gave it a place; false (answered, place given back)
  // when the server cannot keep it.
  bool begin_async_(AsyncWebServerRequest *request, httpd_req_t **copy);
  void send_out_(Out o);
  void sender_();
  void redirect_home_(AsyncWebServerRequest *request) const;
  bool header_ok_(AsyncWebServerRequest *request) const;  // X-Gate-Console: 1 (intake::header_ok)
  // The request's URL for canHandle, handleRequest and handleBody (HTTP task only, one request at a time): off the
  // HTTP task's stack, which web_server_idf fixes
  mutable char url_buf_[AsyncWebServerRequest::URL_BUF_SIZE];
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // The same decision: the first replies (401, 403 or 429) when it refuses, the second only answers.
  bool authorized_(AsyncWebServerRequest *request) const;
  bool authorized_quietly_(AsyncWebServerRequest *request) const;
  bool lan_login_(std::string &user, std::string &password) const;
  mutable ::bust4::console::intake::Throttle throttle_;  // the LAN login (HTTP task only)
  mutable uint32_t login_gen_seen_{0};                   // the LAN login's change count the throttle belongs to

  // The console's view of the network (console::Net): settings are read and set on the bus task, the snapshot of
  // the Wi-Fi state comes from the main loop, and what changes Wi-Fi runs on the main loop (deferred).
  class Network : public ::bust4::console::Net {
   public:
    explicit Network(GateConsole *c) : c_(c) {}
    ::bust4::console::Settings &settings() override { return *this->c_->settings_; }
    View view() const override {
      std::lock_guard<std::mutex> l(this->c_->view_mu_);
      return this->c_->view_;
    }
    void changed(Change c) override;
    void save_wifi(const std::string &ssid, const std::string &psk) override;
    void factory_reset() override;

   private:
    GateConsole *c_;
  };
  // The upload in progress (HTTP task only; the server reads one request's body at a time): its backend, its request,
  // the first error (ota::OTAResponseTypes, 0 none) and the bytes written.
  void upload_end_(AsyncWebServerRequest *request);
  void upload_abort_(const char *why);
  mutable AsyncWebServerRequest *upload_ok_{nullptr};  // the upload canHandle let through (set per upload request)
  std::unique_ptr<ota::OTABackend> ota_;
  AsyncWebServerRequest *ota_request_{nullptr};
  int ota_error_{0};
  size_t ota_written_{0};
  std::vector<uint8_t> ota_head_;                 // the image's first bytes, until intake::app_image can read them
  AsyncWebServerRequest *ota_head_req_{nullptr};  // the upload whose head is still coming
  void apply_(::bust4::console::Net::Change c);  // main loop
  void save_settings_();                          // main loop
  bool store_failed_{false};                      // main loop: the last save_settings_ failed
  void ap_tick_(uint32_t now);                    // main loop, once a second
  void refresh_view_();                           // main loop
  void button_tick_(uint32_t now);  // main loop, every pass (a blink needs more than the 1 s tick)
  void led_tick_(uint32_t now);
  void led_write_(bool on);
  bool led_configured_() const {
#ifdef USE_OUTPUT
    return this->status_pin_ != nullptr || this->status_out_ != nullptr;
#else
    return this->status_pin_ != nullptr;
#endif
  }
  GPIOPin *button_pin_{nullptr};
  GPIOPin *status_pin_{nullptr};
#ifdef USE_OUTPUT
  output::BinaryOutput *status_out_{nullptr};
#endif
  ::bust4::console::button::Debounce button_;
  bool button_at_boot_{false};  // pressed while the unit started: ignored until it is released
  ::bust4::console::button::Led led_phase_{::bust4::console::button::Led::REST};
  uint32_t led_phase_at_{0};
  bool led_on_{false};
  bool led_written_{false};  // one write whatever the first phase, so an inverted LED starts right
  std::string yaml_user_, yaml_password_;
  uint32_t fallback_ms_{90000};
  bool has_button_{false};
  std::unique_ptr<::bust4::console::Settings> settings_;
  Network network_{this};
  ESPPreferenceObject pref_;
  mutable std::mutex view_mu_;
  ::bust4::console::Net::View view_;
  // The access point's windows: the first boot (until a network is joined, then until 15 minutes after the last
  // client left) and the temporary one (a button); the last time a client was on it.
  void mark_joined_();  // main loop: joined, stored in the record and in its own preference
  ESPPreferenceObject joined_pref_;
  // wifi's saved network, read back before joined is marked; whether the YAML has networks (they come back without
  // it); when the joined network's save was last tried again (main loop)
  ESPPreferenceObject sta_pref_;
  bool yaml_sta_{false};
  bool sta_saved_{false};  // the console saved a network this boot: joined waits for its record
  uint32_t sta_saved_at_{0};
  bool first_tick_{true};
  bool ap_started_once_{false};
  uint32_t ap_start_at_{0};
  // A network being tried (not saved until it joins): since when (main loop)
  bool rejoin_{false};
  uint32_t rejoin_at_{0};
  wifi::WiFiAP old_;  // the network before it, in RAM only, restored if the new one does not connect
  bool setup_window_{false};
  bool temp_window_{false};
  uint32_t last_client_{0};
  uint32_t last_tick_{0};
#endif
  // The Host header names this device (intake::host_ok): standalone its AP or station address or <name>.local (the
  // captive DNS answers every name with the AP's address); without a login any IPv4 literal or <name>.local.
  bool host_ok_(AsyncWebServerRequest *request) const;
  web_server_base::WebServerBase *base_;
  bust4::Bust4 *hub_;
  Link link_;
  std::unique_ptr<::bust4::console::Console> console_;
  std::atomic<::bust4::console::Console *> ready_{nullptr};  // set once console_ exists: the bus task may use it
  const uint8_t *page_{nullptr};
  size_t page_len_{0};
  std::vector<std::string> languages_;
  ::bust4::console::intake::Cap cap_{GATE_CONSOLE_IN_FLIGHT};
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<Job> jobs_;  // for the bus task
  std::deque<Out> out_;   // for the sender task
  std::thread sender_thread_;
};

}  // namespace esphome::gate_console
