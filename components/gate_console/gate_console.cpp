// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "gate_console.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_pthread.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"
#include <lwip/sockets.h>
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
#include <lwip/opt.h>
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esphome/components/captive_portal/captive_portal.h"
#include "esphome/components/wifi/scan_list.h"
#include "esphome/components/wifi/wifi_component.h"
#include "esphome/core/helpers.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome::gate_console {

static const char *const TAG = "gate_console";

// on_ap(): AP 192.168.4.1/24, station 10.0.0.7/24 unless noted.
static_assert(on_ap(0xC0A80401, 0xC0A80402, 0xC0A80401, 0xFFFFFF00, 0x0A000007, 0xFFFFFF00), "AP client");
static_assert(on_ap(0xC0A80401, 0xC0A80402, 0xC0A80401, 0xFFFFFF00, 0, 0), "AP only, station down");
static_assert(!on_ap(0x0A000007, 0x0A000009, 0xC0A80401, 0xFFFFFF00, 0x0A000007, 0xFFFFFF00), "LAN client");
static_assert(!on_ap(0xC0A80401, 0x0A000009, 0xC0A80401, 0xFFFFFF00, 0x0A000007, 0xFFFFFF00),
              "LAN client addressing the AP's address through the station");
static_assert(!on_ap(0xC0A80401, 0xC0A80402, 0xC0A80401, 0xFFFFFF00, 0xC0A80409, 0xFFFFFF00),
              "station on the AP's subnet: no way to tell");
static_assert(!on_ap(0xC0A80401, 0xC0A80402, 0xC0A80401, 0xFFFFFF00, 0xC0A80009, 0xFFFF0000),
              "station subnet containing the AP's");
static_assert(!on_ap(0xC0A80401, 0xC0A80402, 0, 0, 0x0A000007, 0xFFFFFF00), "AP down");
static_assert(!on_ap(0xC0A80401, 0x0A000009, 0xC0A80401, 0, 0, 0), "AP without a netmask");

#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
static_assert(IP_FORWARD == 0 && IP_NAPT == 0, "manage_network: AP clients must not be routed to the LAN");
#if LWIP_IPV6
static_assert(LWIP_IPV6_FORWARD == 0, "manage_network: AP clients must not be routed to the LAN over IPv6");
#endif
#endif

using ::bust4::console::Console;
using ::bust4::console::Response;
namespace intake = ::bust4::console::intake;

static std::string_view view(const StringRef &s) { return {s.c_str(), s.size()}; }

// The form body the server read before asking the handlers (intake::body_read_first), which it keeps protected; read
// through a pointer to the member named by a class derived from it (C++ allows that). A rename upstream fails this
// build. Never instantiated.
struct FormBody : AsyncWebServerRequest {
  static const std::string &of(const AsyncWebServerRequest &r) { return r.*(&FormBody::post_query_); }
};

static const char *status_line(int status) {
  switch (status) {
    case 200: return "200 OK";
    case 400: return "400 Bad Request";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 409: return "409 Conflict";
    case 429: return "429 Too Many Requests";
    case 502: return "502 Bad Gateway";
    case 503: return "503 Service Unavailable";
    case 504: return "504 Gateway Timeout";
    default: return "500 Internal Server Error";
  }
}

static void respond(httpd_req_t *r, const char *status, const char *type, const char *body, size_t len,
                    bool gzip = false) {
  httpd_resp_set_status(r, status);
  httpd_resp_set_type(r, type);
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  // Not in a frame of another site: the page's buttons drive a gate
  httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
  httpd_resp_set_hdr(r, "Content-Security-Policy", "frame-ancestors 'none'");
  httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
  if (gzip)
    httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
  httpd_resp_send(r, body, len);
}

static void reply(AsyncWebServerRequest *request, const char *status, const char *type, const char *body) {
  respond(*request, status, type, body, strlen(body));
}

static void reply(AsyncWebServerRequest *request, const Response &r) {
  respond(*request, status_line(r.status), r.type.c_str(), r.body.data(), r.body.size());
}

#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
// wifi has no public call to start or stop its access point while the station is connected. These reach its own
// (setup_ap_config_, disable_ap_) through explicit instantiations, which C++ exempts from access checks. A rename or a
// signature change upstream fails this build; a change of what they do (the portal, the station) compiles silently,
// so every ESPHome version bump needs the access point re-tested on hardware (start, stop, captive portal).
namespace {
using WifiCall = void (wifi::WiFiComponent::*)();
struct SetupAp {
  friend WifiCall reach(SetupAp);
};
struct DisableAp {
  friend WifiCall reach(DisableAp);
};
template<typename Tag, WifiCall M> struct Reach {
  friend WifiCall reach(Tag) { return M; }
};
template struct Reach<SetupAp, &wifi::WiFiComponent::setup_ap_config_>;
template struct Reach<DisableAp, &wifi::WiFiComponent::disable_ap_>;
}  // namespace

void GateConsole::start_ap() { (wifi::global_wifi_component->*reach(SetupAp{}))(); }
void GateConsole::stop_ap() { (wifi::global_wifi_component->*reach(DisableAp{}))(); }

int GateConsole::ap_clients() const {
  wifi_sta_list_t list{};
  return esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
}

// IPv4 in network byte order, also from an IPv4-mapped IPv6 address; false for anything else.
static bool ipv4_of(const sockaddr_storage &a, uint32_t &out) {
  if (a.ss_family == AF_INET) {
    out = reinterpret_cast<const sockaddr_in &>(a).sin_addr.s_addr;
    return true;
  }
#if LWIP_IPV6
  if (a.ss_family == AF_INET6) {
    const auto *b = reinterpret_cast<const uint8_t *>(&reinterpret_cast<const sockaddr_in6 &>(a).sin6_addr);
    static const uint8_t MAPPED[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    if (memcmp(b, MAPPED, sizeof MAPPED) != 0)
      return false;
    memcpy(&out, b + 12, 4);
    return true;
  }
#endif
  return false;
}

bool GateConsole::arrived_on_ap(AsyncWebServerRequest *request) const {
  // On an open access point nobody proved anything: its clients need the LAN login. Asked each time, as the AP's
  // password may change at runtime.
  wifi_config_t ap_config{};
  if (esp_wifi_get_config(WIFI_IF_AP, &ap_config) != ESP_OK || ap_config.ap.authmode == WIFI_AUTH_OPEN)
    return false;
  const int fd = httpd_req_to_sockfd(*request);
  sockaddr_storage local{}, peer{};
  socklen_t local_len = sizeof local, peer_len = sizeof peer;
  uint32_t l, p;
  if (getsockname(fd, reinterpret_cast<sockaddr *>(&local), &local_len) != 0 ||
      getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &peer_len) != 0 || !ipv4_of(local, l) ||
      !ipv4_of(peer, p))
    return false;
  esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  esp_netif_ip_info_t a{}, s{};
  if (ap == nullptr || !esp_netif_is_netif_up(ap) || esp_netif_get_ip_info(ap, &a) != ESP_OK)
    return false;
  if (sta == nullptr || esp_netif_get_ip_info(sta, &s) != ESP_OK)
    return false;
  return on_ap(ntohl(l), ntohl(p), ntohl(a.ip.addr), ntohl(a.netmask.addr), ntohl(s.ip.addr), ntohl(s.netmask.addr));
}

void GateConsole::set_lan_login(const char *username, const char *password) {
  if (username == nullptr || username[0] == '\0' || password == nullptr || password[0] == '\0' ||
      strlen(username) + strlen(password) > 254) {
    ESP_LOGW(TAG, "LAN login ignored: needs a username and a password, together at most 254 bytes");
    return;
  }
  this->yaml_user_ = username;
  this->yaml_password_ = password;
}

// Copies, so a change on the bus task (Settings) never pulls a string from under the HTTP task; user and password
// come from one locked read, so they always belong together. With web_server its login (codegen) is the only one.
bool GateConsole::lan_login_(std::string &user, std::string &password) const {
#ifdef USE_WEBSERVER
  user = this->yaml_user_;
  password = this->yaml_password_;
  return !user.empty() && !password.empty();
#else
  return this->settings_ != nullptr && this->settings_->login(user, password) && !user.empty() && !password.empty();
#endif
}

// No login (or not a usable one) fails closed: the server's authenticate() lets an empty one through. A request
// without credentials is a browser's first try, not a failure; too many wrong ones in a row lock the LAN login out
// for a while (intake::Throttle). Each request is checked once: the firmware upload in canHandle() (before its body),
// every other request in handleRequest() (a POST's form body the server read already; no other POST is claimed).
bool GateConsole::authorized_quietly_(AsyncWebServerRequest *request) const {
  // On the access point its WPA2 password is the login
  if (this->arrived_on_ap(request))
    return true;
  std::string user, password;
  if (!this->lan_login_(user, password))
    return false;
#ifndef USE_WEBSERVER
  // A new login: failures and a lockout earned by the old one (open tabs that still send it) no longer count
  const uint32_t gen = this->settings_->login_generation();
  if (gen != this->login_gen_seen_) {
    this->login_gen_seen_ = gen;
    this->throttle_.reset();
  }
#endif
  const auto header = request->get_header("Authorization");
  if (this->throttle_.locked(millis()) || !header.has_value())
    return false;
  if (request->authenticate(user.c_str(), password.c_str())) {
    this->throttle_.ok();
    return true;
  }
  // The same wrong credentials again (a tab polling with an old login) count once
  if (this->throttle_.failed(millis(), fnv1_hash(header.value()) | 1))
    ESP_LOGW(TAG, "%d wrong LAN logins in a row: the LAN login is refused for %u s", intake::Throttle::TRIES,
             unsigned(intake::Throttle::LOCK_MS / 1000));
  return false;
}

bool GateConsole::authorized_(AsyncWebServerRequest *request) const {
  if (this->authorized_quietly_(request))
    return true;
  std::string user, password;
  if (!this->lan_login_(user, password)) {
    reply(request, "403 Forbidden", "text/plain",
          "The console is served on the access point only until a login is set");
    return false;
  }
  if (this->throttle_.locked(millis())) {
    reply(request, Console::error(429, "locked", "too many wrong logins: try again in a moment"));
    return false;
  }
  request->requestAuthentication();
  return false;
}

static std::string ip_text(const char *ifkey) {
  esp_netif_t *n = esp_netif_get_handle_from_ifkey(ifkey);
  esp_netif_ip_info_t i{};
  if (n == nullptr || !esp_netif_is_netif_up(n) || esp_netif_get_ip_info(n, &i) != ESP_OK || i.ip.addr == 0)
    return "";
  char b[16];
  snprintf(b, sizeof b, IPSTR, IP2STR(&i.ip));
  return b;
}

// ---------------- firmware upload (POST /console/api/ota)

static constexpr int OTA_NOT_APP = -1;  // ota_error_: the first bytes are not an app image (intake::app_image)
static constexpr int OTA_NOT_NOW = -2;  // ota_error_: service mode ended during the upload

void GateConsole::upload_abort_(const char *why) {
  ESP_LOGW(TAG, "Firmware upload aborted: %s", why);
  if (this->ota_)
    this->ota_->abort();
  this->ota_.reset();
  this->ota_request_ = nullptr;
}

// The body in chunks, after canHandle claimed it (service mode, login, Host, the raw image type). The backend is
// web_server's (begin with the announced size, write, end); any error aborts and the rest is read and dropped. The app
// image check waits for its first APP_HEAD bytes, however the chunks split them. An upload that ends early (the client
// went, a read failed) gets no handleRequest: the request's end callback aborts it.
static constexpr size_t APP_HEAD = 36;  // intake::app_image reads this many

void GateConsole::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
  if (index == 0) {
    // Only the upload canHandle let through: /update and a refused upload are claimed only to be refused, and the
    // server still hands over what came with their headers
    if (request != this->upload_ok_ || !intake::upload_body(view(request->url_to(this->url_buf_))))
      return;
    if (this->ota_)  // cannot happen (one body at a time, each ends in the callback below): never two at once
      this->upload_abort_("a new upload started");
    this->ota_error_ = 0;
    this->ota_written_ = 0;
    this->ota_head_.clear();
    this->ota_head_req_ = request;
  }
  if (request == this->ota_head_req_) {
    const size_t take = std::min(len, APP_HEAD - this->ota_head_.size());
    this->ota_head_.insert(this->ota_head_.end(), data, data + take);
    data += take;
    len -= take;
    if (this->ota_head_.size() < APP_HEAD)
      return;  // the rest of the head in the next chunk; a body shorter than it ends in upload_end_
    this->ota_head_req_ = nullptr;
    if (!intake::app_image(this->ota_head_.data(), this->ota_head_.size())) {
      this->ota_error_ = OTA_NOT_APP;
      ESP_LOGW(TAG, "Firmware upload refused: not an app image (a factory image, or another file)");
      return;
    }
    this->ota_ = ota::make_ota_backend();
    auto err = this->ota_->begin(total);  // the backend refuses an image too big for the partition before a byte
    if (err == ota::OTA_RESPONSE_OK)
      err = this->ota_->write(this->ota_head_.data(), this->ota_head_.size());
    if (err != ota::OTA_RESPONSE_OK) {
      this->ota_error_ = err;
      this->ota_->abort();
      this->ota_.reset();
      ESP_LOGW(TAG, "Firmware upload refused at start: error %d", int(err));
      return;
    }
    ESP_LOGI(TAG, "Firmware upload: %u bytes announced", unsigned(total));
    this->ota_written_ = this->ota_head_.size();
    this->ota_request_ = request;
    request->onDisconnect([this, request]() {
      if (this->ota_request_ == request && this->ota_)
        this->upload_abort_("the upload ended early");
    });
  }
  if (!this->ota_ || request != this->ota_request_ || len == 0)
    return;
  const auto err = this->ota_->write(data, len);
  if (err != ota::OTA_RESPONSE_OK) {
    this->ota_error_ = err;
    this->upload_abort_("write failed");
    return;
  }
  this->ota_written_ += len;
}

void GateConsole::upload_end_(AsyncWebServerRequest *request) {
  if (request == this->ota_head_req_) {  // ended before the image's head was whole: no app image
    this->ota_head_req_ = nullptr;
    this->ota_error_ = OTA_NOT_APP;
  }
  if (this->ota_ && this->ota_request_ == request && this->ota_error_ == 0 &&
      this->ota_written_ == request->contentLength()) {
    auto *c = this->ready_.load();
    if (c == nullptr || !intake::upload_commit(c->service_on(millis()))) {
      this->ota_error_ = OTA_NOT_NOW;
      this->upload_abort_("service mode ended during the upload");
    }
  }
  if (this->ota_ && this->ota_request_ == request && this->ota_error_ == 0 &&
      this->ota_written_ == request->contentLength()) {
    const auto err = this->ota_->end();
    if (err == ota::OTA_RESPONSE_OK) {
      this->ota_.reset();  // the backend keeps the update lock until the restart
      this->ota_request_ = nullptr;
      this->upload_ok_ = nullptr;
      ESP_LOGI(TAG, "Firmware upload done (%u bytes): restarting", unsigned(this->ota_written_));
      reply(request, "200 OK", "application/json", R"({"ok":true,"code":"updated"})");
      // As web_server's upload: after the answer went out
      this->set_timeout(100, []() { App.safe_reboot(); });
      return;
    }
    this->ota_error_ = err;
  }
  if (this->ota_)
    this->upload_abort_("incomplete");
  const bool mine = request == this->upload_ok_;
  this->upload_ok_ = nullptr;
  if (!mine)
    return reply(request, Console::error(403, "upload_refused",
                                         "refused: needs service mode, the login and an image body"));
  if (this->ota_error_ == OTA_NOT_APP)
    return reply(request, Console::error(400, "ota_image", "not an app image for this board (a factory image?)"));
  if (this->ota_error_ == OTA_NOT_NOW)
    return reply(request, Console::error(403, "upload_refused",
                                         "service mode ended during the upload: nothing changed"));
  char body[112];
  snprintf(body, sizeof body, R"j({"ok":false,"code":"ota_failed","error":"the update failed (error %d)","ota_error":%d})j",
           this->ota_error_, this->ota_error_);
  reply(request, this->ota_error_ == ota::OTA_RESPONSE_ERROR_UPDATE_BUSY ? "409 Conflict" : "500 Internal Server Error",
        "application/json", body);
}

// ---------------- the network the console owns

// The temporary and first-boot access points stay this long after their last client left.
static constexpr uint32_t AP_LINGER_MS = 15u * 60u * 1000u;
static constexpr size_t MAX_NETWORKS = 20;
static constexpr uint32_t AP_RETRY_MS = 30000;
// The button's contact bounce and the LED's two blink rates (half periods). The hold table is console/button.h.
static constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;
static constexpr uint32_t LED_SLOW_MS = 500;
static constexpr uint32_t LED_FAST_MS = 100;

using Change = ::bust4::console::Net::Change;

// Wi-Fi changes wait a moment, so the answer goes out before the access point or the station drops.
static constexpr uint32_t ANSWER_FIRST_MS = 300;

void GateConsole::Network::changed(Change c) {
  this->c_->set_timeout(ANSWER_FIRST_MS, [c = this->c_, what = c]() { c->apply_(what); });
}

void GateConsole::Network::save_wifi(const std::string &ssid, const std::string &psk) {
  this->c_->set_timeout(ANSWER_FIRST_MS, [c = this->c_, ssid, psk]() {
    auto *w = wifi::global_wifi_component;
    const auto cur = w->get_sta();
    // The network it is on: nothing changes (a save would replace the YAML's network, manual IP and all, with these two)
    if (w->is_connected() && ssid == cur.get_ssid().c_str() && psk == cur.get_password().c_str())
      return;
    if (!c->rejoin_) {
      // The network it leaves, whole (manual IP, BSSID, EAP), in RAM only: put back if the new one does not connect
      // (ap::rejoin, ap_tick_). A second try while one runs keeps the first one's: the one it tries was never saved.
      // With several networks in the YAML only the selected one comes back: set_sta replaces the list.
      c->old_ = cur;
    }
    // Tried, not saved: wifi's save goes to the preference its start() chose, and a restart mid-try must come back
    // on the network that worked. ap_tick_ saves it once it joined (still the boot's preference: start() never
    // reran), or puts the previous one back. start_connecting leaves the current link, from any state.
    wifi::WiFiAP ap;
    ap.set_ssid(ssid);
    ap.set_password(psk);
    c->rejoin_ = true;
    c->rejoin_at_ = millis();
    w->set_sta(ap);
    w->start_connecting(ap);
  });
}

void GateConsole::Network::factory_reset() {
  // After the answer went out
  this->c_->set_timeout(500, [c = this->c_]() { c->factory_reset(); });
}

void GateConsole::factory_reset() {
  ESP_LOGW(TAG, "Factory reset: settings and Wi-Fi credentials erased, restarting");
  global_preferences->reset();
  App.safe_reboot();
}

// joined also in a preference of its own, never versioned: a record a later firmware cannot read must not bring the
// default-password access point up on a deployed unit.
static constexpr uint32_t JOINED = 0x4A4F494E;

void GateConsole::mark_joined_() {
  this->settings_->set_joined();
  const uint32_t v = JOINED;
  this->joined_pref_.save(&v);
  this->save_settings_();
}

void GateConsole::save_settings_() {
  const auto r = this->settings_->record();
  this->store_failed_ = !this->pref_.save(&r) || !global_preferences->sync();  // /info: store_failed
  if (this->store_failed_)
    ESP_LOGE(TAG, "Settings not stored: they last until the next restart");
}

void GateConsole::apply_(Change c) {
  auto *w = wifi::global_wifi_component;
  switch (c) {
    case Change::AP_PASSWORD: {
      wifi::WiFiAP ap = w->get_ap();
      ap.set_password(this->settings_->ap_password());
      w->set_ap(ap);
      // A password that changed back to the default turned fallback off
      w->set_ap_timeout(this->settings_->fallback() ? this->fallback_ms_ : 0);
      if (w->is_ap_active()) {
        // Its clients must join again with the new password; the loop starts the captive portal again
        ESP_LOGI(TAG, "Access point password changed: restarting the access point");
        this->stop_ap();
        this->start_ap();
      }
      break;
    }
    case Change::FALLBACK:
      w->set_ap_timeout(this->settings_->fallback() ? this->fallback_ms_ : 0);
      break;
    case Change::LOGIN:
    case Change::LANGUAGE:
      break;
  }
  this->save_settings_();
}

void GateConsole::start_temporary_ap() {
  ESP_LOGI(TAG, "Temporary access point: up until %u min after its last client left", unsigned(AP_LINGER_MS / 60000));
  this->temp_window_ = true;
  this->last_client_ = millis();
  this->ap_tick_(this->last_client_);
}

void GateConsole::button_tick_(uint32_t now) {
  if (this->button_pin_ == nullptr)
    return;
  uint32_t held_ms = 0;
  if (this->button_.feed(this->button_pin_->digital_read(), now, BUTTON_DEBOUNCE_MS, held_ms)) {
    const auto action = ::bust4::console::button::held(held_ms, this->button_at_boot_).release;
    this->button_at_boot_ = false;
    if (action == ::bust4::console::button::Action::TEMPORARY_AP) {
      this->start_temporary_ap();
    } else if (action == ::bust4::console::button::Action::FACTORY_RESET) {
      this->factory_reset();
    }
  }
}

void GateConsole::led_tick_(uint32_t now) {
  if (!this->led_configured_())
    return;
  auto phase = ::bust4::console::button::Led::REST;
  if (this->button_.down)
    phase = ::bust4::console::button::held(now - this->button_.down_at, this->button_at_boot_).led;
  if (phase == ::bust4::console::button::Led::REST) {
    auto *w = wifi::global_wifi_component;
    phase = ::bust4::console::button::rest(w->is_ap_active(), w->is_connected());
  }
  if (phase != this->led_phase_) {
    this->led_phase_ = phase;
    this->led_phase_at_ = now;
  }
  bool on = phase == ::bust4::console::button::Led::SOLID;
  if (phase == ::bust4::console::button::Led::SLOW_BLINK)
    on = (now - this->led_phase_at_) / LED_SLOW_MS % 2 == 0;
  else if (phase == ::bust4::console::button::Led::FAST_BLINK)
    on = (now - this->led_phase_at_) / LED_FAST_MS % 2 == 0;
  this->led_write_(on);
}

void GateConsole::led_write_(bool on) {
  if (on == this->led_on_ && this->led_written_)
    return;
  this->led_on_ = on;
  this->led_written_ = true;
  if (this->status_pin_ != nullptr)
    this->status_pin_->digital_write(on);
#ifdef USE_OUTPUT
  if (this->status_out_ != nullptr)
    this->status_out_->set_state(on);
#endif
}

// The access point wanted now (ap::wanted): the first-boot window, the temporary one, or no network saved (then it is the
// only way in, unless the unit joined before and has the default password). Otherwise wifi's own fallback rule decides while no network is connected (fallback on); with fallback off the
// access point goes down. Asked again every second, so an access point wifi took down on a reconnect comes back.
void GateConsole::ap_tick_(uint32_t now) {
  auto *w = wifi::global_wifi_component;
  if (w->is_disabled())
    return;
  const bool connected = w->is_connected();
  const int clients = this->ap_clients();
  if (clients > 0)
    this->last_client_ = now;
  if (this->first_tick_) {
    // Joined is only a real connection (below), kept in its own unversioned preference, never a network saved
    this->first_tick_ = false;
    // A unit that joined before, with no network saved now and the default password: wifi's start brought its own
    // access point up (no network saved) a second or two before; it goes down at this tick or the next (ap::wanted
    // says no), the only time it is up by itself, and only the button's temporary access point opens it again.
    if (this->settings_->joined() && !w->has_sta() && this->settings_->ap_default())
      ESP_LOGW(TAG, "Joined before, no network saved and the default access point password: access point off "
                    "(the button opens it)");
  }
  if (this->rejoin_) {
    using ::bust4::console::ap::Rejoin;
    const auto trial = w->get_sta();
    char on[wifi::SSID_BUFFER_SIZE];
    const bool on_trial = connected && std::strcmp(w->wifi_ssid_to(on), trial.get_ssid().c_str()) == 0;
    const auto r = ::bust4::console::ap::rejoin(on_trial, now - this->rejoin_at_);
    // Without a network before it the try goes on: nothing to put back, and it is saved whenever it joins
    if (r == Rejoin::KEEP || (r == Rejoin::RESTORE && this->old_.get_ssid().size() != 0)) {
      this->rejoin_ = false;
      if (r == Rejoin::KEEP) {
        ESP_LOGI(TAG, "The new network joined: saved");
        w->save_wifi_sta(trial.get_ssid(), trial.get_password());
        this->sta_saved_ = true;
      } else {
        // Nothing was saved, so the preference still holds this one
        ESP_LOGW(TAG, "The new network did not connect within %u s: back to the previous one",
                 unsigned(::bust4::console::ap::REJOIN_MS / 1000));
        w->set_sta(this->old_);
        w->start_connecting(this->old_);
      }
      const auto psk = this->old_.get_password();  // the old password leaves RAM
      std::memset(const_cast<char *>(psk.c_str()), 0, psk.size());
      this->old_ = wifi::WiFiAP{};
    }
  }
  // The first network joined: the first-boot access point stays until its clients are gone a while. Joined is marked
  // only once a network the console saved reads back from wifi's own record (its save discards a failed write): else
  // a restart would find neither it nor the first-boot access point. The save is tried again.
  if (::bust4::console::ap::mark_joined(connected, this->rejoin_, this->settings_->joined())) {
    const auto sta = w->get_sta();
    wifi::SavedWifiSettings rec{};
    // A YAML network joined as it is needs no record; one the console saved must read back, YAML or not
    if ((this->yaml_sta_ && !this->sta_saved_) ||
        (this->sta_pref_.load(&rec) && std::strcmp(rec.ssid, sta.get_ssid().c_str()) == 0 &&
         std::strcmp(rec.password, sta.get_password().c_str()) == 0)) {
      this->mark_joined_();
      this->last_client_ = now;
    } else if (now - this->sta_saved_at_ >= AP_RETRY_MS) {
      ESP_LOGW(TAG, "The joined network did not read back from its record: saving it again");
      this->sta_saved_at_ = now;
      w->save_wifi_sta(sta.get_ssid(), sta.get_password());
    }
  }
  if (now - this->last_client_ >= AP_LINGER_MS) {
    this->temp_window_ = false;
    if (this->settings_->joined())  // before the first join the first-boot access point has no end
      this->setup_window_ = false;
  }
  const bool want = ::bust4::console::ap::wanted(this->setup_window_, this->temp_window_, w->has_sta(),
                                                 this->settings_->joined(), this->settings_->ap_default());
  const bool active = w->is_ap_active();
  if (want && !active) {
    // A start that failed is tried again only after a while: each try logs the access point's setup
    if (!this->ap_started_once_ || now - this->ap_start_at_ >= AP_RETRY_MS) {
      this->ap_started_once_ = true;
      this->ap_start_at_ = now;
      this->start_ap();
    }
  } else if (!want && active && (connected || !this->settings_->fallback())) {
    this->stop_ap();
  } else if (active && captive_portal::global_captive_portal != nullptr &&
             !captive_portal::global_captive_portal->is_active()) {
    // A phone joining lands in the console (decision: on every access point of ours, the temporary one too)
    captive_portal::global_captive_portal->start();
  }
}

void GateConsole::refresh_view_() {
  auto *w = wifi::global_wifi_component;
  ::bust4::console::Net::View v;
#ifdef USE_WEBSERVER
  v.web_login = true;
#endif
  v.button = this->has_button_;
  v.ap_active = w->is_ap_active();
  v.ap_clients = this->ap_clients();
  v.connected = w->is_connected();
  if (v.connected) {
    char b[wifi::SSID_BUFFER_SIZE];
    v.ssid = w->wifi_ssid_to(b);
    v.ip = ip_text("WIFI_STA_DEF");
  } else if (w->has_sta()) {
    const wifi::WiFiAP sta = w->get_sta();  // by value: the StringRef below points into it
    const auto ssid = sta.get_ssid();
    v.ssid.assign(ssid.c_str(), ssid.size());
  }
  v.fallback_s = this->fallback_ms_ / 1000;
  v.store_failed = this->store_failed_;
  {
    wifi::ScanResultsLock lock(w);
    const auto &results = w->get_scan_result();
    for (const auto &r : results) {
      bool lock_icon = false;
      if (v.networks.size() >= MAX_NETWORKS || !wifi::should_show_scan_entry(results, r, lock_icon))
        continue;
      const auto ssid = r.get_ssid();
      v.networks.push_back({std::string(ssid.c_str(), ssid.size()), r.get_rssi(), lock_icon});
    }
  }
  std::lock_guard<std::mutex> l(this->view_mu_);
  this->view_ = std::move(v);
}

void GateConsole::loop() {
  const uint32_t now = millis();
  this->button_tick_(now);
  this->led_tick_(now);
  if (now - this->last_tick_ < 1000)
    return;
  this->last_tick_ = now;
  this->ap_tick_(now);
  this->refresh_view_();
}

#endif

bool GateConsole::host_ok_(AsyncWebServerRequest *request) const {
  const auto header = request->get_header("Host");
  if (!header.has_value())
    return false;
  const std::string_view name(App.get_name().c_str(), App.get_name().size());
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  return intake::host_ok(header.value(), name, {ip_text("WIFI_AP_DEF"), ip_text("WIFI_STA_DEF")}, false);
#else
  return intake::host_ok(header.value(), name, {}, true);
#endif
}

// Standalone: to the console at the address the request came in on, so a phone sent here by a connectivity check (any
// name) lands on an address whose POSTs pass the Host check. Otherwise relative.
bool GateConsole::header_ok_(AsyncWebServerRequest *request) const {
  const auto h = request->get_header("X-Gate-Console");
  return intake::header_ok(h.has_value() ? h.value().c_str() : nullptr);
}

void GateConsole::redirect_home_(AsyncWebServerRequest *request) const {
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  sockaddr_storage local{};
  socklen_t len = sizeof local;
  uint32_t ip;
  if (getsockname(httpd_req_to_sockfd(*request), reinterpret_cast<sockaddr *>(&local), &len) == 0 &&
      ipv4_of(local, ip)) {
    // The port the request came in on: web_server may listen on another than 80
    uint16_t port = 80;
    if (local.ss_family == AF_INET)
      port = ntohs(reinterpret_cast<const sockaddr_in &>(local).sin_port);
#if LWIP_IPV6
    else
      port = ntohs(reinterpret_cast<const sockaddr_in6 &>(local).sin6_port);
#endif
    char url[48];
    const auto *b = reinterpret_cast<const uint8_t *>(&ip);
    if (port == 80)
      snprintf(url, sizeof url, "http://%u.%u.%u.%u/console/", b[0], b[1], b[2], b[3]);
    else
      snprintf(url, sizeof url, "http://%u.%u.%u.%u:%u/console/", b[0], b[1], b[2], b[3], unsigned(port));
    return request->redirect(url);
  }
#endif
  request->redirect("/console/");
}

void GateConsole::setup() {
  ::bust4::console::Options o;
  const auto &name = App.get_friendly_name().empty() ? App.get_name() : App.get_friendly_name();
  o.name.assign(name.c_str(), name.size());
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  o.build = ESPHOME_VERSION " standalone";
#elif defined(USE_WEBSERVER)
  o.build = ESPHOME_VERSION " guest";
#else
  o.build = ESPHOME_VERSION " plain";
#endif
  o.languages = this->languages_;
#ifdef USE_WIFI
  o.link = [] {
    auto *w = wifi::global_wifi_component;
    ::bust4::console::Link l;
    l.connected = w->is_connected();
    if (l.connected) {
      char b[wifi::SSID_BUFFER_SIZE];
      l.ssid = w->wifi_ssid_to(b);
      l.rssi = w->wifi_rssi();
      char ip[network::IP_ADDRESS_BUFFER_SIZE];
      bool v4 = false;
      for (const auto &a : w->wifi_sta_ip_addresses())  // the list has empty slots; the first IPv4 wins, else any
        if (a.is_set() && (l.ip.empty() || (a.is_ip4() && !v4))) {
          l.ip = a.str_to(ip);
          v4 = a.is_ip4();
        }
    }
    return l;
  };
#endif
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // Before wifi's setup, which starts the first-boot access point with what is set here
  auto *w = wifi::global_wifi_component;
  const wifi::WiFiAP yaml = w->get_ap();  // by value: the StringRef below points into it
  const auto yaml_ap = yaml.get_password();
  this->settings_ = std::make_unique<::bust4::console::Settings>(std::string(yaml_ap.c_str(), yaml_ap.size()),
                                                                 this->yaml_user_, this->yaml_password_);
  this->pref_ = global_preferences->make_preference<::bust4::console::Record>(fnv1_hash("gate_console_settings"), true);
  ::bust4::console::Record stored;
  if (!this->pref_.load(&stored))
    ESP_LOGI(TAG, "No stored settings: defaults");
  else if (!this->settings_->load(stored))
    ESP_LOGW(TAG, "Stored settings not readable (another version or damaged): defaults");
  this->joined_pref_ = global_preferences->make_preference<uint32_t>(fnv1_hash("gate_console_joined"), true);
  this->yaml_sta_ = w->has_sta();  // before wifi's start() adds a saved one
  // The record wifi's start() loads: its key rule in ESPHome 2026.11 WiFiComponent::start()
  this->sta_pref_ = global_preferences->make_preference<wifi::SavedWifiSettings>(
      this->yaml_sta_ ? App.get_config_version_hash() : 88491487UL, true);
  uint32_t joined = 0;
  if (this->joined_pref_.load(&joined) && joined == JOINED)
    this->settings_->set_joined();
  wifi::WiFiAP ap = w->get_ap();
  ap.set_password(this->settings_->ap_password());
  w->set_ap(ap);
  w->set_ap_timeout(this->settings_->fallback() ? this->fallback_ms_ : 0);
  this->setup_window_ = !this->settings_->joined();
  this->last_client_ = millis();
  o.net = &this->network_;
  this->refresh_view_();
  if (this->button_pin_ != nullptr) {
    this->button_pin_->setup();
    // Pressed while the unit starts (the devkit's BOOT is a strap pin): ignored until it is released
    this->button_.start(this->button_pin_->digital_read(), millis());
    this->button_at_boot_ = this->button_.down;
  }
  if (this->status_pin_ != nullptr)
    this->status_pin_->setup();
#endif
  this->console_ = std::make_unique<Console>(this->link_, o);
#ifdef USE_GATE_CONSOLE_RAW_SEND
  this->console_->enable_raw();
#endif
  this->ready_ = this->console_.get();
  // The sender: the console's responses and the page, to clients however slow
  esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
  cfg.stack_size = 4096;
  cfg.prio = 5;
  cfg.thread_name = "gate_console";
  esp_pthread_set_cfg(&cfg);
  this->sender_thread_ = std::thread([this] { this->sender_(); });
  esp_pthread_set_cfg(&(cfg = esp_pthread_get_default_config()));  // later threads of this task get the defaults

  this->base_->init();
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  if (this->settings_->ap_password().empty())
    ESP_LOGW(TAG, "The access point has no password: its clients get the LAN login too");
  this->base_->add_handler_without_auth(this);
#else
  this->base_->add_handler(this);
#endif
#ifndef USE_WEBSERVER
  // Without web_server nothing answers a request no handler claims: the server would close its connection silently.
  // A body is not read: its reading side shut (as /update's), so a slow one cannot hold the HTTP task.
  this->base_->get_server()->onNotFound([](AsyncWebServerRequest *request) {
    if (request->contentLength())
      shutdown(httpd_req_to_sockfd(*request), SHUT_RD);
    reply(request, "404 Not Found", "text/plain", "Nothing matches the given URI");
  });
#endif
}

void GateConsole::dump_config() {
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  std::string user, password;
  ESP_LOGCONFIG(TAG, "Gate Console: /console/, manages the network; LAN login %s; access point password %s; fallback %s",
                this->lan_login_(user, password) ? "set" : "not set",
                this->settings_->ap_default() ? "the default" : "changed", this->settings_->fallback() ? "on" : "off");
  ESP_LOGCONFIG(TAG, "  Button: %s; status LED: %s", this->button_pin_ != nullptr ? "set" : "none",
                this->led_configured_() ? "set" : "none");
#elif defined(USE_WEBSERVER_AUTH)
  ESP_LOGCONFIG(TAG, "Gate Console: /console/, login from web_server_base");
#else
  ESP_LOGCONFIG(TAG, "Gate Console: /console/, no login (requests by IP address or <name>.local only)");
#endif
  ESP_LOGCONFIG(TAG, "  Requests in flight: at most %d; raw send: %s; page: %u bytes", GATE_CONSOLE_IN_FLIGHT,
#ifdef USE_GATE_CONSOLE_RAW_SEND
                "built in",
#else
                "not built in",
#endif
                unsigned(this->page_len_));
}

// ---------------- bus task

void GateConsole::bus_tap(char dir, const uint8_t *f, size_t n, uint32_t now) {
  if (auto *c = this->ready_.load())
    c->tap(dir, f, n, now);
}

void GateConsole::bus_step(uint32_t now) {
  auto *c = this->ready_.load();
  if (c == nullptr)
    return;
  // A Stop asked meanwhile is queued first, and goes out before the waiting requests run: they wait for the next step
  c->step(now);
  if (c->stop_waiting())
    return;
  std::deque<Job> todo;
  {
    std::lock_guard<std::mutex> l(this->mu_);
    todo.swap(this->jobs_);
  }
  for (auto &j : todo) {
    httpd_req_t *copy = j.copy;
    c->handle(j.req, [this, copy](Response r) { this->send_out_({copy, std::move(r), false}); }, now);
  }
  c->step(now);
}

// ---------------- sender task

void GateConsole::send_out_(Out o) {
  {
    std::lock_guard<std::mutex> l(this->mu_);
    this->out_.push_back(std::move(o));
  }
  this->cv_.notify_one();
}

void GateConsole::sender_() {
  for (;;) {
    Out o;
    {
      std::unique_lock<std::mutex> l(this->mu_);
      this->cv_.wait(l, [this] { return !this->out_.empty(); });
      o = std::move(this->out_.front());
      this->out_.pop_front();
    }
    if (o.page) {
      respond(o.copy, "200 OK", "text/html; charset=utf-8", reinterpret_cast<const char *>(this->page_),
              this->page_len_, true);
    } else {
      respond(o.copy, status_line(o.resp.status), o.resp.type.c_str(), o.resp.body.data(), o.resp.body.size());
    }
    httpd_req_async_handler_complete(o.copy);
    this->cap_.end();
  }
}

// ---------------- HTTP task

// After the cap gave a place: the request kept for the sender, or (false) answered and its place given back.
bool GateConsole::begin_async_(AsyncWebServerRequest *request, httpd_req_t **copy) {
  if (httpd_req_async_handler_begin(*request, copy) != ESP_OK) {
    this->cap_.end();
    reply(request, Console::error(500, "async", "the server could not keep the request"));
    return false;
  }
  return true;
}

void GateConsole::serve_page_(AsyncWebServerRequest *request) {
  if (!this->cap_.begin())
    return reply(request, Console::busy());
  httpd_req_t *copy;
  if (this->begin_async_(request, &copy))
    this->send_out_({copy, {}, true});
}

void GateConsole::api_(AsyncWebServerRequest *request, const StringRef &url, bool post) {
  static constexpr size_t PREFIX = sizeof "/console/api/" - 1;
  ::bust4::console::Request r;
  r.post = post;
  r.path.assign(url.c_str() + PREFIX, url.size() - PREFIX);
  // Arguments in the query or a POST's form body (claim_post: a form's type, at most FORM_MAX bytes), the secrets
  // in the body only (Request::arg, Console::secret_). A GET with a body is refused.
  if (!post && request->contentLength())
    return reply(request, Console::error(400, "body", "arguments go in the query string"));
  httpd_req_t *hr = *request;
  if (const size_t n = httpd_req_get_url_query_len(hr)) {
    std::string q(n + 1, '\0');
    if (httpd_req_get_url_query_str(hr, &q[0], n + 1) == ESP_OK) {
      q.resize(n);
      r.parse_query(q);
    }
  }
  if (post) {
    const std::string &body = FormBody::of(*request);
    if (!intake::form_whole(body, request->contentLength())) {
      shutdown(httpd_req_to_sockfd(*request), SHUT_RD);  // the rest of a short read is not waited for
      return reply(request, Console::error(400, "body", "the form body did not arrive whole"));
    }
    r.parse_form(body);
  }
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  r.on_ap = this->arrived_on_ap(request);
#endif
  if (this->hub_->is_failed())
    return reply(request, Console::error(503, "hub_failed", "the BusT4 hub failed to start: nothing reaches the bus"));
  switch (intake::admit(Console::is_stop(r), this->cap_)) {
    case intake::Admit::STOP:  // never behind the cap or the queue: the bus task sends it before its next frame
      return reply(request, this->console_->stop());
    case intake::Admit::BUSY:
      return reply(request, Console::busy());
    case intake::Admit::QUEUE:
      break;
  }
  // A Stop after this refuses its motion when the bus task runs it (Console::handle)
  r.stamped = true;
  r.stops = this->console_->stops_now();
  httpd_req_t *copy;
  if (!this->begin_async_(request, &copy))
    return;
  std::lock_guard<std::mutex> l(this->mu_);
  this->jobs_.push_back({std::move(r), copy});
}

bool GateConsole::canHandle(AsyncWebServerRequest *request) const {
  const StringRef url = request->url_to(this->url_buf_);
  const auto method = request->method();
  if (method != HTTP_GET && method != HTTP_POST)
    return false;
  const bool post = method == HTTP_POST;
  if (intake::console_path(view(url))) {
    // A GET is claimed and gets its login check (or redirect) in handleRequest
    if (!post) {
#if !defined(USE_GATE_CONSOLE_MANAGE_NETWORK) && !defined(USE_WEBSERVER_AUTH)
      // No login: a page of any site could reach the console under a name its DNS answers with this device's
      // address (DNS rebinding); such a name is never an IP literal or <name>.local
      return this->host_ok_(request);
#else
      return true;
#endif
    }
    const auto type = request->get_header("Content-Type");
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
    // The firmware upload: everything decided here, before the server reads a byte of the image for us
    // (service mode, the header, the raw image type, the Host, the login last: one login try
    // per request). A refused one is claimed too, with its reading side shut as /update's: the server's body read
    // ends at once and it answers 400 itself, nothing reads the body, and handleBody takes the body of upload_ok_ only.
    if (url == intake::UPLOAD_PATH.data()) {
      auto *c = this->ready_.load();
      const bool ok = c != nullptr &&
                      intake::claim_upload(this->header_ok_(request), request->contentLength(),
                                           type.has_value() ? type.value().c_str() : nullptr, c->service_on(millis())) &&
                      this->host_ok_(request) && this->authorized_quietly_(request);
      this->upload_ok_ = ok ? request : nullptr;
      if (!ok)
        shutdown(httpd_req_to_sockfd(*request), SHUT_RD);
      return true;
    }
#endif
    // A POST whose body the server has read already (or that has none) is claimed and answered in handleRequest:
    // refused (intake::refuse_post, the login) before anything acts. Any other body would be read for the claiming
    // handler before handleRequest: not claimed (the server answers 404, or without web_server a 404 of ours).
    return intake::body_read_first(type.has_value() ? type.value().c_str() : nullptr);
  }
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // Uploads to /update are claimed (body or not) and refused: unclaimed, captive_portal's upload handler would take
  // them while the portal runs, with no login. The console owns updates. Its reading side is closed now, before the
  // server reads a body byte: the server's next read ends, and lwIP resets the connection if the client sends more,
  // so a slow body cannot hold the HTTP task.
  if (intake::closed_update(post, view(url))) {
    shutdown(httpd_req_to_sockfd(*request), SHUT_RD);
    return true;
  }
#ifndef USE_WEBSERVER
  // Every other GET: a phone joining the AP lands in the console
  return !post;
#else
  if (post)
    return false;
  // Next to web_server: captive_portal's form and network list (no login) never reach it, here or on the LAN
  if (url == "/wifisave" || url == "/config.json")
    return true;
  // While the portal runs, a phone's connectivity check (a name the captive DNS answered) lands in the console
  // (and / itself on the access point, so neither captive_portal's form nor web_server's login greets it)
  return captive_portal::global_captive_portal != nullptr && captive_portal::global_captive_portal->is_active() &&
         (url == "/" || !this->host_ok_(request)) && this->arrived_on_ap(request);
#endif
#endif
#if !defined(USE_GATE_CONSOLE_MANAGE_NETWORK) && !defined(USE_WEBSERVER)
  // Plain build: nothing else serves /, so it opens the console (handleRequest redirects)
  if (!post && url == "/")
    return true;
#endif
  return false;
}

void GateConsole::handleRequest(AsyncWebServerRequest *request) {
  const StringRef url = request->url_to(this->url_buf_);
  const bool post = request->method() == HTTP_POST;
  // A GET's body is never read (api_ refuses it): its reading side shut, so a slow one cannot hold the HTTP task
  if (!post && request->contentLength())
    shutdown(httpd_req_to_sockfd(*request), SHUT_RD);
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // Both decided in canHandle: no login challenge, no second login try counted
  if (intake::closed_update(post, view(url)))
    return reply(request, "403 Forbidden", "text/plain", "Updates go through the console's Device tab");
  if (post && url == intake::UPLOAD_PATH.data())
    return this->upload_end_(request);
#endif
  if (post && intake::console_path(view(url))) {
    // Standalone, the header, the body and the Host before the login: a page that does not name this device (DNS
    // rebinding, through the captive DNS too) costs no login try. Elsewhere web_server_base checked the login before
    // this handler (no lockout there); a build with a login relies on it instead of the Host check.
#if defined(USE_GATE_CONSOLE_MANAGE_NETWORK) || !defined(USE_WEBSERVER_AUTH)
    const bool host = this->host_ok_(request);
#else
    const bool host = true;
#endif
    const auto type = request->get_header("Content-Type");
    const auto no = intake::refuse_post(this->header_ok_(request), request->contentLength(),
                                        type.has_value() ? type.value().c_str() : nullptr, host);
    if (no.status != 0)
      return reply(request, Console::error(no.status, no.code, no.text));
  }
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  if (!this->authorized_(request))
    return;
#endif
  if (!intake::console_path(view(url)))
    return this->redirect_home_(request);
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
  // A page asked for by another name (a connectivity check, a name the captive DNS answered): to this device's own
  // address, where the console's POSTs pass the Host check
  if (!post && !this->host_ok_(request))
    return this->redirect_home_(request);
#endif
  if (url == "/console/api/ping" && !post) {
    char body[288];
    // stack_free: the least free stack of the server's task so far, in bytes; heap_min: the least free heap since
    // start; heap_block: the largest block free now; uptime_s: seconds since start (the Device tab shows them)
    char mem[128];
    snprintf(mem, sizeof mem, R"("heap":%u,"heap_min":%u,"heap_block":%u,"uptime_s":%llu,"stack_free":%u)",
             (unsigned) esp_get_free_heap_size(), (unsigned) esp_get_minimum_free_heap_size(),
             (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned long long) (esp_timer_get_time() / 1000000), (unsigned) uxTaskGetStackHighWaterMark(nullptr));
#ifdef USE_GATE_CONSOLE_MANAGE_NETWORK
    snprintf(body, sizeof body, R"({"ok":true,"code":"ok","build":"standalone",%s,"via_ap":%s,"ap_clients":%d})", mem,
             this->arrived_on_ap(request) ? "true" : "false", this->ap_clients());
#else
    snprintf(body, sizeof body, R"({"ok":true,"code":"ok","build":"%s",%s})",
#ifdef USE_WEBSERVER
             "guest",
#else
             "plain",
#endif
             mem);
#endif
    return reply(request, "200 OK", "application/json", body);
  }
  switch (intake::route(post, view(url))) {
    case intake::Route::HOME:
      return this->redirect_home_(request);
    case intake::Route::PAGE:
      return this->serve_page_(request);
    case intake::Route::API:
      return this->api_(request, url, post);
    case intake::Route::NOT_FOUND:
      break;
  }
  reply(request, "404 Not Found", "application/json", R"({"ok":false,"code":"not_found","error":"no such path"})");
}

}  // namespace esphome::gate_console
