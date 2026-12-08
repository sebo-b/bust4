# bust4

An open BusT4 stack for gate and door automation: the protocol specification, a portable C++17 library, and ESPHome
components that put an ESP32 on the bus as a Home Assistant hub, as the control unit for a lone radio receiver, or as
a technician's web console.

**Status: 1.0.** What has run on hardware: see [Status](#status).

## What it is

BusT4 is the wired bus that links a gate's control unit, its plug-in radio receiver, programming tools and
interfaces. bust4 has four parts:

- [`spec/`](spec/README.md): an independent specification of the bus, with machine-readable tables.
- [`lib/`](docs/reference/library.md): a C++17 library generated from those tables: frame codec, messages,
  descriptors, a sans-I/O bus engine, and clients for the control unit and the radio receiver. No platform code.
- [`components/bust4`](docs/reference/bust4.md): an ESPHome hub with cover, sensors, buttons, register entities,
  remote keys as events and remote management.
- [`components/gate_console`](docs/reference/gate_console.md): a technician's web page and
  [REST API](docs/reference/rest-api.md) on the same ESP: status, commands, menu, diagnostics, remotes, a bus view.

## What it is not

- Not a replacement for the control unit's own safety functions (photocells, force limits): it sends commands as a
  remote or a tool would.
- Not a firmware updater: it never sends bootloader frames (spec
  [chapter 10](spec/10-firmware-update.md)).
- Not affiliated with any manufacturer, and not tested on most of the equipment the spec describes.

## Compatible equipment

As the spec identifies it ([spec/README.md](spec/README.md#status),
[Appendix A](spec/appendix-a-family-formats.md)):

- **Control units** with a BusT4 header: the spec's reference set of ten profiles (HO7124, HO7124 with older
  firmware, MC800, MC824H, RB500HS, SO2000, S4BAR, WIDES, SN6041, DPRO924). Spec functions tagged `TESTED` ran on an
  HO7124; a control unit outside the set may differ.
- **Radio receivers** in the control unit's SM socket, or alone on the bus: `TESTED` on an OXILR.
- **Interfaces**: the BiDi-WiFi module (its ESP32), or any ESP32 with a suitable level shifter
  ([guides](docs/guides/)).

## Three ways to use it

| You want | Use | Start here |
|---|---|---|
| The gate in Home Assistant: cover, state, position, buttons, remote keys as events | `bust4` hub, role `tool`, on the control unit's header | [cu-header.md](docs/guides/cu-header.md) or [bidi-wifi.md](docs/guides/bidi-wifi.md) |
| A radio receiver without a control unit: remotes as events, remote management | `bust4` hub, role `control_unit` | [receiver.md](docs/guides/receiver.md) |
| A technician's console in a browser, no Home Assistant needed | the generic Gate Console firmware ([download](https://github.com/sebo-b/bust4/releases/latest)) | [bidi-wifi.md](docs/guides/bidi-wifi.md#the-generic-gate-console-firmware), [bench.md](docs/guides/bench.md#the-generic-firmware-on-a-devkit) |

No hardware yet? The [bench guide](docs/guides/bench.md) runs everything against the simulator on the ESPHome host
platform.

Minimal hub YAML (ESP32, ESP-IDF, ESPHome 2026.11.0 or later):

```yaml
external_components:
  - source: github://sebo-b/bust4@main
    components: [bust4]

bust4:
  tx_pin: GPIO21
  rx_pin: GPIO18
  role: tool

cover:
  - platform: bust4
    name: Gate
```

More: [examples/](examples/), and every option in the [reference](docs/reference/bust4.md).

## The Gate Console

The console on a BiDi-WiFi module next to an HO7124 control unit and an OXILR receiver (remote serial numbers and
counters hidden):

<table>
<tr>
<td><a href="docs/images/console-overview.png"><img src="docs/images/console-overview.png" width="260" alt="Overview: state, status and commands"></a><br>Overview: state, status, commands</td>
<td><a href="docs/images/console-settings.png"><img src="docs/images/console-settings.png" width="260" alt="Settings: the control unit's menu"></a><br>Settings: the unit's menu, checked writes</td>
<td><a href="docs/images/console-diagnostics.png"><img src="docs/images/console-diagnostics.png" width="260" alt="Diagnostics: the fault log"></a><br>Diagnostics: fault log, BlueBus devices</td>
</tr>
<tr>
<td><a href="docs/images/console-remotes.png"><img src="docs/images/console-remotes.png" width="260" alt="Remotes: the receiver's memory"></a><br>Remotes: list, learn, add, edit</td>
<td><a href="docs/images/console-bus.png"><img src="docs/images/console-bus.png" width="260" alt="Bus: devices and live frames"></a><br>Bus: devices, live decoded frames</td>
<td></td>
</tr>
</table>

## Safety

**This software drives gates.** A gate or door can injure or kill. Read spec
[§9.1](spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation) before transmitting anything.

- **Keep the gate in view** whenever anything may send a motion command, and test every setting change with someone
  watching the gate.
- **Stop comes first.** A Stop goes before every other frame waiting to be sent and drops queued motion commands.
  While the console uploads firmware it cannot send a Stop.
- **Nothing on its own.** The firmware transmits only reads a user started, the reads its configured entities need
  at start and after a reconnect, finding the control unit, and in role `control_unit` the replies a receiver needs.
  No polling by the firmware; a console page open on the Overview reads the unit after each state event and every
  2 s while the gate moves.
- **Writes are checked.** Every value is checked against the register's descriptor read from the unit, sent once and
  read back. The hub never writes a register the spec tags `DANGER`; the console writes one only in service mode with
  the value typed again. The menu actions `04/0A`, `0B` and `0C` and the receiver memory erase need service mode, the
  value typed again and, on a real installation, the owner's approval; `04/11` and `04/13` are left to raw send.
- **Never sent:** bootloader frames, on any path.
- **Service mode** on the console: every write, remote change, raw frame and setting needs it; it ends by itself after
  30 minutes without one.
- **Role `control_unit` only on a bus with no control unit.** It listens first and goes silent when it hears one, but
  that check is not proof.
- **Protect the network side.** Anyone who reaches the native API or the console can move the gate: encrypt the API,
  set a console login, and keep both on a network you trust.

## Status

1.0. Tested on hardware:

- the bus wiring on a control unit's header and on a receiver's socket (see the guides);
- role `control_unit` with an OXILR receiver: key presses and holds, the remote list, learning, removing, disabling
  and enabling remotes;
- role `tool` on a BiDi-WiFi module next to an HO7124 control unit and an OXILR receiver, through the Gate Console
  (plain build): discovery, identity and status, the menu with every register, diagnostics, the remote list and the
  receiver configuration read; open, close and Stop from the console, live state events; OTA updates; the cover's
  open and close from Home Assistant;
- the same reads through the Gate Console next to an MC800 control unit (firmware `CHA00b`): discovery, identity
  and status, the menu with every register, diagnostics with the self-test's result, the remote list and the receiver
  configuration;
- the Gate Console's plain build next to a receiver (role `control_unit`): remote list, service mode, disable and
  enable;
- the generic firmware on an ESP32 devkit: first setup from a phone, the login and access point settings, the
  button and status LED, an upload from the console that stays across resets.

Untested on hardware: the cover's Stop and position, the sensors, buttons and register entities on a control unit; register writes and the
menu actions (`04/0A`, `0B`, `0C`) from the console; go to position (`04/0F`); hold-to-run; the receiver PIN; the
console's remotes stored from typed codes, edited, or stored after a listening session; the receiver memory erase
(`0A/20`), the key and certificate view (`0A/31`-`35`) and the coding type (`0A/41`); the self-test (`04/DE`); the
power supply pages and the menus of devices other than the control unit. Those have run only in the host tests and against the simulator, which shares the library's reading of the
spec. The guides list what is untested for each setup.

## Repository

| Path | What |
|---|---|
| [spec/](spec/README.md) | The protocol specification |
| [lib/](docs/reference/library.md) | The C++ library |
| [components/](docs/reference/bust4.md) | ESPHome components `bust4` and `gate_console` |
| [web/](web/) | The console's page, embedded into the firmware at build time |
| [sim/](sim/) | The simulator: test support with made-up products |
| [examples/](examples/) | ESPHome YAML and a host program |
| [docs/](docs/) | [Reference](docs/reference/), [guides](docs/guides/) |
| [tests/](tests/) | Host and end-to-end tests: `tests/run.sh` |
| [tools/](tools/) | Table generator, layer check, page embedder |

## Contributing and security

See [CONTRIBUTING.md](CONTRIBUTING.md) for building, testing and the rules every change follows, and
[SECURITY.md](SECURITY.md) to report a vulnerability privately. Changes: [CHANGELOG.md](CHANGELOG.md).

## Disclaimer

This is an independent work. It is not affiliated with, endorsed by or supported by Nice S.p.A. Nice, BusT4, BlueBus,
Oview, OXI, HOPP and other product names are trademarks of their respective owners and are used only to identify
compatible equipment. This software comes with no warranty: you are responsible for the safety and regulatory
compliance of any installation you connect it to.

## License

[Apache License, Version 2.0](LICENSE).
