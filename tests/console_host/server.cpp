// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The Gate Console on this machine: the console service and the simulator behind a minimal HTTP/1.1 server, so the API
// tests and the page run without ESPHome. Test support only: no login, loopback only, one request per connection.
//
//   console_host --port 8099 [--role tool|control_unit] [--raw] [--service-ms N] [--listen-ms N] [--page file.html]
//                [--learn-serial HEX] [--receiver silent|refusing] [--fixture swing|sliding|barrier|ho7124] [--net]
//                [--devices]
// --devices: the simulated power supply and second receiver are on the bus too; --learn-serial: an unstored remote presses its key while learn mode runs (default: nobody); --receiver: the simulated
// receiver answers nothing, or refuses every write; --fixture: the simulated control unit (role tool); --net: the
// console owns a pretend network (the Device tab: settings kept in memory, Wi-Fi saves and a factory reset recorded).
//
// As on the device (bust4/console/intake.h, the same decisions): a POST with no Content-Type or a form's is claimed and
// refused without the console header (403 header), with a body that is not a form (400 body; over 1024 bytes the
// server's own plain 400, as the device's), with a form body that is not whole (400 body) or,
// as there is no login here, unless it names an IP literal or <name>.local (403 host); a GET to another name is not
// claimed. A Stop is answered on the connection's own thread at once; every other API request waits for the bus
// thread, at most CAP of them in flight, beyond that 503 with code busy. Not claimed: 404 without JSON, as the
// device's server answers.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include "bust4/console/console.h"
#include "bust4/console/intake.h"
#include "bust4/roles/emulator.h"
#include "sim.h"

using namespace bust4;
using console::Response;
namespace intake = console::intake;

namespace {

constexpr int CAP = 4;  // requests in flight, as the standalone build

uint32_t clock_ms() {
  static const auto t0 = std::chrono::steady_clock::now();
  return 1000 + uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
}

// The bus, the simulator on its far side (single wire: our frames come back as echo) and, in role control_unit, the
// emulator. Everything here runs on the bus thread.
struct Host : console::Hub {
  bool cu_role;
  sim::Sim s;
  transport::Bus wire;
  std::unique_ptr<roles::Emulator> emu;
  Host(bool control_unit, uint32_t listen_ms, const sim::Fixture &cu)
      : cu_role(control_unit), s(cu), wire(control_unit ? sim::CU : link::ME) {
    s.inject_truncated = false;
    s.cu_present = !control_unit;
    s.rx_search = control_unit;  // a bare receiver looks for a control unit (spec 6.10)
    s.learn_serial = 0;
    if (control_unit) emu = std::make_unique<roles::Emulator>(wire, 0x03, listen_ms, true);
  }
  bool control_unit_role() const override { return cu_role; }
  bool may_transmit() const override { return !emu || emu->mode() == roles::Emulator::Mode::RUNNING; }
  link::Addr receiver() const override { return sim::RX; }

 private:
  transport::Bus &bus() override { return wire; }
};

// The network a standalone build owns, pretended: settings in memory, a fixed scan; a factory reset forgets them.
struct FakeNet : console::Net {
  console::Settings s{"gate_admin", "", ""};
  std::string saved;
  console::Settings &settings() override { return s; }
  View view() const override {
    View v;
    v.ap_active = true;
    v.ap_clients = 1;
    v.ssid = saved;
    v.fallback_s = 90;
    v.networks = {{"Home", -55, true}, {"Guest \"open\"", -70, false}};
    return v;
  }
  void changed(Change) override {}
  void save_wifi(const std::string &ssid, const std::string &) override { saved = ssid; }
  void factory_reset() override {
    s.load(console::Record{});
    saved.clear();
  }
};

struct Job {
  console::Request req;
  std::function<void(Response)> done;
};

std::mutex jobs_mu;
std::deque<Job> jobs;
intake::Cap cap{CAP};
const char *const NAME = "console-host";

void bus_thread(Host &host, console::Console &con) {
  auto deliver = [&](const link::Bytes &f, uint32_t now) {
    link::Bytes b{0};
    b.insert(b.end(), f.begin(), f.end());
    host.wire.feed(b.data(), b.size(), now);
  };
  if (host.emu) host.emu->start(clock_ms());
  for (;;) {
    const uint32_t now = clock_ms();
    host.s.tick(now);
    link::Bytes f;
    while (host.s.poll(now, f)) deliver(f, now);
    host.wire.tick(now);
    if (host.emu) host.emu->tick(now);
    // as on the device: a Stop goes out before the waiting requests run
    con.step(now);
    std::deque<Job> todo;
    if (!con.stop_waiting()) {
      std::lock_guard<std::mutex> l(jobs_mu);
      todo.swap(jobs);
    }
    for (auto &j : todo) con.handle(j.req, std::move(j.done), now);
    con.step(now);
    if (host.wire.poll_tx(now, f)) {
      host.wire.sent(now);
      deliver(f, now);  // echo
      link::Bytes b{0};
      b.insert(b.end(), f.begin(), f.end());
      host.s.feed(b.data(), b.size(), now);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

const char *reason(int status) {
  switch (status) {
    case 200: return "OK";
    case 302: return "Found";
    case 429: return "Too Many Requests";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Error";
  }
}

void send_response(int c, const Response &r, const std::string &extra = "") {
  const std::string head = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\nContent-Type: " + r.type +
                           "\r\nContent-Length: " + std::to_string(r.body.size()) +
                           "\r\nCache-Control: no-store\r\nConnection: close\r\n" + extra + "\r\n";
  send(c, head.data(), head.size(), MSG_NOSIGNAL);
  send(c, r.body.data(), r.body.size(), MSG_NOSIGNAL);
}

void serve(int c, console::Console &con, const std::string &page) {
  std::string in;
  char b[4096];
  ssize_t n;
  while (in.find("\r\n\r\n") == std::string::npos && in.size() < 16384 && (n = recv(c, b, sizeof b, 0)) > 0) in.append(b, n);
  const size_t end = in.find("\r\n\r\n");
  if (end == std::string::npos) return;
  std::istringstream lines(in.substr(0, end));
  std::string method, target, line, host, type;
  lines >> method >> target;
  std::getline(lines, line);
  bool header = false, typed = false;
  size_t length = 0;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string low = intake::lower(line);
    const size_t colon = line.find(':');
    std::string value = colon == std::string::npos ? "" : line.substr(colon + 1);
    value.erase(0, value.find_first_not_of(' '));
    if (low.rfind("x-gate-console:", 0) == 0) header = intake::header_ok(value.c_str());
    if (low.rfind("content-length:", 0) == 0) length = strtoul(value.c_str(), nullptr, 10);
    if (low.rfind("host:", 0) == 0) host = value;
    if (low.rfind("content-type:", 0) == 0) typed = true, type = value;
  }
  const size_t q = target.find('?');
  const std::string path = target.substr(0, q);
  const bool post = method == "POST";
  const Response not_claimed{404, "text/html", "Nothing matches the given URI"};
  // As the standalone build: /update is claimed and its reading side closed before any body byte
  if (intake::closed_update(post, path)) {
    shutdown(c, SHUT_RD);
    return send_response(c, {403, "text/plain", "Updates go through the console's Device tab"});
  }
  // The firmware upload, a stub that counts the image's bytes: its body read only when intake's rule lets it through;
  // a refused one is answered with its reading side shut (as the device), and the image must start as an app image
  if (post && path == intake::UPLOAD_PATH) {
    if (!intake::host_ok(host, NAME, {}, true) ||
        !intake::claim_upload(header, length, typed ? type.c_str() : nullptr, con.service_on(clock_ms()))) {
      shutdown(c, SHUT_RD);
      return send_response(c, console::Console::error(403, "upload_refused", "refused"));
    }
    std::string body = in.substr(end + 4);
    while (body.size() < length && (n = recv(c, b, sizeof b, 0)) > 0) body.append(b, size_t(n));
    if (body.size() < length) return;  // the client went: nothing written
    if (!intake::upload_body(path) ||
        !intake::app_image(reinterpret_cast<const uint8_t *>(body.data()), body.size()))
      return send_response(c, console::Console::error(400, "ota_image", "not an app image"));
    if (!intake::upload_commit(con.service_on(clock_ms())))
      return send_response(c, console::Console::error(403, "upload_refused", "service mode ended"));
    return send_response(c, {200, "application/json", "{\"ok\":true,\"code\":\"updated\",\"bytes\":" + std::to_string(body.size()) + "}"});
  }
  if (!intake::console_path(path)) {
    // the standalone build's catch-all: every other GET to the console
    if (method != "GET") return send_response(c, not_claimed);
    return send_response(c, {302, "text/plain", ""}, "Location: /console/\r\n");
  }
  if (!post && method != "GET") return send_response(c, not_claimed);
  // no login here: only a name a rebinding page cannot have
  const bool host_ok = intake::host_ok(host, NAME, {}, true);
  if (post) {
    const char *t = typed ? type.c_str() : nullptr;
    if (!intake::body_read_first(t)) return send_response(c, not_claimed);
    // the device's server itself refuses a form body over its header limit (FORM_MAX) before any handler: plain 400
    if (length > intake::FORM_MAX) {
      shutdown(c, SHUT_RD);
      return send_response(c, {400, "text/html", "Bad Request"});
    }
    const auto no = intake::refuse_post(header, length, t, host_ok);
    if (no.status != 0) return send_response(c, console::Console::error(no.status, no.code, no.text));
  } else if (!host_ok) {
    return send_response(c, not_claimed);
  }
  switch (intake::route(post, path)) {
    case intake::Route::HOME:
      return send_response(c, {302, "text/plain", ""}, "Location: /console/\r\n");
    case intake::Route::PAGE:
      // the page counts in the cap, as on the device
      if (!cap.begin()) return send_response(c, console::Console::busy());
      send_response(c, {200, "text/html; charset=utf-8", page});
      cap.end();
      return;
    case intake::Route::NOT_FOUND:
      return send_response(c, console::Console::error(404, "not_found", "no such path"));
    case intake::Route::API:
      break;
  }
  if (!post && length) return send_response(c, console::Console::error(400, "body", "arguments go in the query string"));
  if (!post && path == "/console/api/ping") {  // as the device's, without memory figures; uptime from the first ping
    static const auto t0 = std::chrono::steady_clock::now();
    const auto up = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
    return send_response(c, {200, "application/json",
                             "{\"ok\":true,\"code\":\"ok\",\"build\":\"host\",\"uptime_s\":" + std::to_string(up) + "}"});
  }
  console::Request r;
  r.post = post;
  r.path = path.substr(sizeof "/console/api/" - 1);
  if (q != std::string::npos) r.parse_query(target.substr(q + 1));
  if (post && length) {  // a form body (claim_post), at most FORM_MAX bytes: arguments and the secrets
    std::string body = in.substr(end + 4);
    while (body.size() < length && (n = recv(c, b, sizeof b, 0)) > 0) body.append(b, size_t(n));
    if (body.size() < length) return;
    body.resize(length);
    if (!intake::form_whole(body, length))
      return send_response(c, console::Console::error(400, "body", "the form body did not arrive whole"));
    r.parse_form(body);
  }
  switch (intake::admit(console::Console::is_stop(r), cap)) {
    case intake::Admit::STOP:
      return send_response(c, con.stop());
    case intake::Admit::BUSY:
      return send_response(c, console::Console::busy());
    case intake::Admit::QUEUE:
      break;
  }
  r.stamped = true;  // as on the device: a Stop after this refuses its motion
  r.stops = con.stops_now();
  auto got = std::make_shared<std::pair<std::mutex, std::condition_variable>>();
  auto out = std::make_shared<std::unique_ptr<Response>>();
  {
    std::lock_guard<std::mutex> l(jobs_mu);
    jobs.push_back({r, [got, out](Response x) {
                      std::lock_guard<std::mutex> l(got->first);
                      *out = std::make_unique<Response>(std::move(x));
                      got->second.notify_all();
                    }});
  }
  {
    std::unique_lock<std::mutex> l(got->first);
    got->second.wait(l, [&] { return *out != nullptr; });
  }
  send_response(c, **out);
  cap.end();
}

}  // namespace

int main(int argc, char **argv) {
  int port = 8099;
  bool control_unit = false, raw = false, devices = false;
  FakeNet net;
  uint32_t listen_ms = 12000, learn_serial = 0;
  std::string receiver, fixture = "swing";
  console::Options o;
  o.name = NAME;
  o.build = "host";
  o.simulator = true;
  o.link = [] { return console::Link{true, "HomeNet", "192.0.2.10", -61}; };  // a pretend connection, both builds
  std::string page = "<!doctype html><title>Gate Console</title><p>no page: run with --page";
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const char *v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--raw") {
      raw = true;
      continue;
    }
    if (a == "--net") {
      o.net = &net;
      continue;
    }
    if (a == "--devices") {
      devices = true;
      continue;
    }
    if (!v) {
      std::cerr << "missing value for " << a << "\n";
      return 2;
    }
    i++;
    if (a == "--port") port = atoi(v);
    else if (a == "--role") control_unit = std::string(v) == "control_unit";
    else if (a == "--service-ms") o.service_ms = uint32_t(strtoul(v, nullptr, 10));
    else if (a == "--listen-ms") listen_ms = uint32_t(strtoul(v, nullptr, 10));
    else if (a == "--learn-serial") learn_serial = uint32_t(strtoul(v, nullptr, 16));
    else if (a == "--receiver") receiver = v;
    else if (a == "--fixture") fixture = v;
    else if (a == "--page") {
      std::ifstream f(v);
      std::stringstream ss;
      ss << f.rdbuf();
      page = ss.str();
    } else {
      std::cerr << "unknown argument " << a << "\n";
      return 2;
    }
  }
  const sim::Fixture &fx = fixture == "sliding"   ? sim::sliding()
                             : fixture == "barrier" ? sim::barrier()
                             : fixture == "ho7124"  ? sim::swing_ho7124()
                                                    : sim::swing();
  Host host(control_unit, listen_ms, fx);
  host.s.learn_serial = learn_serial;
  host.s.rx_silent = receiver == "silent";
  host.s.rx_refuse_sets = receiver == "refusing";
  host.s.psu_present = host.s.rx2_present = devices;
  console::Console con(host, o);
  if (raw) con.enable_raw();
  host.wire.set_tap([&](char d, const uint8_t *f, size_t n, uint32_t now) {
    con.tap(d, f, n, now);
    if (host.emu) host.emu->tap(d, f, n, now);
  });
  std::thread(bus_thread, std::ref(host), std::ref(con)).detach();
  int srv = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(uint16_t(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(srv, reinterpret_cast<sockaddr *>(&a), sizeof a) || listen(srv, 16)) {
    perror("bind");
    return 1;
  }
  std::cout << "http://127.0.0.1:" << port << "/console/" << std::endl;
  for (;;) {
    const int c = accept(srv, nullptr, nullptr);
    if (c < 0) continue;
    std::thread([c, &con, &page] {
      serve(c, con, page);
      close(c);
    }).detach();
  }
}
