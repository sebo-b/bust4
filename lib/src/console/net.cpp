// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The Device tab: the device's network, access point, LAN login and language, where the console owns them (Net).
// Reading never returns a password, only whether one is set; every write needs service mode, like any other write.
#include "bust4/console/console.h"
#include "json.h"

namespace bust4::console {

namespace J = json;

// The banner's question: the access point's password is the default and the access point can come up (first boot,
// or a button on the unit). store_failed: a setting the console accepted was not stored. first_boot: no network
// joined yet. setup: no network joined, the default access point password or no LAN login (the page opens on the
// Device tab).
std::string Console::net_info_() const {
  if (!o_.net) return "\"managed\":false,\"language\":\"\",\"ap_warn\":false,\"first_boot\":false,\"setup\":false";
  auto &s = o_.net->settings();
  const bool warn = s.ap_default() && (!s.joined() || o_.net->view().button);
  std::string user, password;
  const bool setup = !s.joined() || s.ap_default() || !s.login(user, password);
  return "\"managed\":true,\"language\":" + J::q(s.language()) + ",\"ap_warn\":" + J::b(warn) +
         ",\"store_failed\":" + J::b(o_.net->view().store_failed) + ",\"first_boot\":" + J::b(!s.joined()) +
         ",\"setup\":" + J::b(setup);
}

void Console::settings_get_(const Request &, Reply reply, uint32_t now) {
  std::string langs;
  for (const auto &l : o_.languages) langs += (langs.empty() ? "" : ",") + J::q(l);
  // Every build: the connection now, with its signal (not in "wifi", whose redraw on a change would follow the signal)
  std::string link;
  if (o_.link) {
    const Link l = o_.link();
    link = std::string(",\"link\":{\"connected\":") + J::b(l.connected) + ",\"ssid\":" + J::q(l.ssid) + ",\"ip\":" + J::q(l.ip) +
           ",\"rssi\":" + (l.connected ? std::to_string(l.rssi) : "null") + "}";
  }
  if (!o_.net)
    return reply({200, "application/json",
                  reply_("ok", "\"managed\":false,\"build\":" + J::q(o_.build) + ",\"languages\":[" + langs + "]" + link, now)});
  auto &s = o_.net->settings();
  const Net::View v = o_.net->view();
  std::string user, password, nets;
  const bool login = s.login(user, password);
  for (const auto &n : v.networks)
    nets += (nets.empty() ? "{\"ssid\":" : ",{\"ssid\":") + J::q(n.ssid) + ",\"rssi\":" + std::to_string(n.rssi) +
            ",\"lock\":" + J::b(n.lock) + "}";
  const std::string f = "\"managed\":true,\"build\":" + J::q(o_.build) + ",\"languages\":[" + langs +
                        "],\"language\":" + J::q(s.language()) + ",\"web_login\":" + J::b(v.web_login) +
                        ",\"lan_login\":" + J::b(login) + ",\"ap_default\":" + J::b(s.ap_default()) +
                        ",\"fallback\":" + J::b(s.fallback()) + ",\"fallback_s\":" + J::num(v.fallback_s) +
                        ",\"first_boot\":" + J::b(!s.joined()) + ",\"button\":" + J::b(v.button) +
                        ",\"ap\":{\"active\":" + J::b(v.ap_active) + ",\"clients\":" + J::num(uint32_t(v.ap_clients)) +
                        "},\"wifi\":{\"ssid\":" + (v.ssid.empty() ? "null" : J::q(v.ssid)) +
                        ",\"connected\":" + J::b(v.connected) + ",\"ip\":" + J::q(v.ip) + "},\"networks\":[" + nets + "]" + link;
  reply({200, "application/json", reply_("ok", f, now)});
}

void Console::settings_set_(const Request &r, Reply reply, uint32_t now) {
  if (!o_.net)
    return reply(fail_(404, "not_managed", "this build does not manage its network: the YAML does", now));
  if (!svc_.on(now)) return reply(fail_(403, "service_off", SERVICE_OFF, now));
  Net &net = *o_.net;
  Settings &s = net.settings();
  const std::string what = r.path.substr(sizeof "settings/" - 1);
  const char *err = nullptr;
  if (what == "wifi") {
    const std::string ssid = r.arg("ssid");
    std::string psk;
    if (!secret_(r, "psk", psk, reply, now)) return;
    if (!rules::ssid_ok(ssid)) return reply(fail_(400, "args", "ssid: the network name, 1-32 bytes", now));
    if (!rules::psk_ok(psk))
      return reply(fail_(400, "args", "psk: 8-63 printable characters or 64 hex digits; none for an open network", now));
    net.save_wifi(ssid, psk);
    svc_.touch(now);  // an accepted write keeps service mode on; a refusal does not
    // accepted: the host tries it a moment later, after this answer, and saves it once it joined
    return reply({200, "application/json", reply_("accepted", "", now)});
  }
  if (what == "login") {
    if (net.view().web_login)
      return reply(fail_(409, "web_login", "the login is web_server's (auth: in the YAML)", now));
    if (r.arg("clear") == "1") {
      s.clear_login();
    } else {
      const std::string user = r.arg("user");
      std::string password;
      if (!secret_(r, "password", password, reply, now)) return;
      // Checked before the setter, which would remove the old login on an invalid one: a typo here changes nothing
      if (!rules::login_ok(user, password))
        return reply(fail_(400, "args", "user: 1-32 bytes without ':'; password: 1-64 bytes; no control characters", now));
      err = s.set_login(user, password);
    }
    if (!err) net.changed(Net::Change::LOGIN);
  } else if (what == "ap") {
    std::string password;
    if (!secret_(r, "password", password, reply, now)) return;
    if (!rules::ap_password_ok(password))
      return reply(fail_(400, "args", "password: 8-63 printable characters", now));
    err = s.set_ap_password(password);
    if (!err) net.changed(Net::Change::AP_PASSWORD);
  } else if (what == "fallback") {
    const std::string on = r.arg("on");
    if (on != "1" && on != "0") return reply(fail_(400, "args", "on=1 or on=0", now));
    err = s.set_fallback(on == "1");
    if (err) return reply(fail_(409, "ap_default", "fallback needs an access point password other than the default", now));
    net.changed(Net::Change::FALLBACK);
  } else if (what == "language") {
    // "" (the build's default) only when sent as lang=
    if (!r.has("lang")) return reply(fail_(400, "args", "lang: missing (lang= for the browser's language)", now));
    if (s.set_language(r.arg("lang"), o_.languages))
      return reply(fail_(400, "args", "lang: not a language of this build", now));
    net.changed(Net::Change::LANGUAGE);
  } else if (what == "reset") {
    if (r.arg("confirm") != "reset") return reply(fail_(400, "confirm", "a factory reset needs confirm=reset", now));
    net.factory_reset();
    svc_.touch(now);
    return reply({200, "application/json", reply_("resetting", "", now)});
  } else {
    return reply(fail_(404, "not_found", "no such endpoint", now));
  }
  if (err) return reply(fail_(400, "args", what + ": a value is out of range", now));
  svc_.touch(now);
  reply({200, "application/json", reply_("accepted", "\"ap_default\":" + std::string(J::b(s.ap_default())) +
                                                       ",\"fallback\":" + J::b(s.fallback()), now)});
}

}  // namespace bust4::console
