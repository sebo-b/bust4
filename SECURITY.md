# Security policy

bust4 runs on devices that can open a gate. Please report vulnerabilities privately.

## Reporting

Use GitHub's private vulnerability reporting: the repository's **Security** tab, **Report a vulnerability**. Do not
open a public issue for a vulnerability. Include what is affected, how to reproduce it, and what it lets an attacker
do.

## Scope

In scope:

- The ESPHome components (`components/bust4`, `components/gate_console`) and the console page (`web/`): the login,
  the Host and header checks, service mode, the firmware upload, the access point and Settings, secrets in answers
  or logs.
- Anything that lets the firmware send a frame the safety rules forbid (bootloader frames, unchecked writes), or
  transmit when it should not.
- The library (`lib/`): crashes or memory errors on bus input.

Out of scope:

- The BusT4 protocol itself: it has no authentication; anyone with a wire on the bus can send frames
  ([spec](spec/README.md)).
- ESPHome, ESP-IDF and the browser, unless bust4 uses them unsafely.
- Plain HTTP on the local network and the replay limits of HTTP Digest, which are documented
  ([gate_console.md](docs/reference/gate_console.md#login-and-host-check)).
