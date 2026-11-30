# A BiDi-WiFi module as an ESPHome node

> Facts come from spec chapter 1 and the pins this repository's examples use. Anything marked *untested*
> has not been checked on hardware.

The BiDi-WiFi is a Wi-Fi interface that plugs into a control unit's BusT4 header (spec
[§1.2](../../spec/1-physical-layer.md#12-control-unit-header)). Its ESP32 drives the bus through the module's own line
interface, so with ESPHome and this repository's component it becomes a tool on the bus (role `tool`, address 50 90):
cover, status, position and command buttons in Home Assistant. Or it runs the prebuilt
[Gate Console firmware](#the-generic-gate-console-firmware).

> **Safety.** The module is a tool on the bus (spec [§2.3](../../spec/2-link-layer.md#23-addressing)) and can move the
> gate (spec [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)): keep the gate in
> view whenever you send a motion command.

## What you need

- A BiDi-WiFi module and a way to reach its ESP32's serial port for the first install.
- A meter or a logic analyser for the bench check below.

## Wiring

None beyond the header: installed on a control unit, the module is powered from it.

| GPIO | Use |
|---|---|
| 21 | BusT4 TX (`tx_pin`) |
| 18 | BusT4 RX (`rx_pin`) |

Separate TX and RX lines, as in [gate-basic.yaml](../../examples/gate-basic.yaml).

### TX at its idle level from boot

Spec [§1.1](../../spec/1-physical-layer.md#11-logic-level-bus) requires a device to release the line in every power
state. An interface whose TX stage pulls the line low while its GPIO is undriven blocks the whole bus from reset until
the UART is configured, and a failed boot or safe mode never configures it. With `tx_pin` and `rx_pin` the hub
therefore drives TX high before ESPHome starts (`tx_idle_at_boot: true`, the default for split pins).

**Bench prerequisite, before leaving the module on a control unit:** check that the line stays released through a
reset, a failed boot and power-off (spec §1.1), with a meter or a logic analyser on the bus line. *Untested* on this
module.

### Installing ESPHome

ESPHome replaces the module's software; if you may want it back, take care of that before installing.

1. Take the module off the control unit.
2. Install the YAML over the ESP32's serial port, the usual way for an ESP32 in its download mode. Where the serial
   port and the download-mode pin are on the board is not documented here: find them on your module and check them
   with a meter.
3. Put the module back on the control unit. Later updates go over the air (`ota:` in the YAML below).

## YAML

Needs a `secrets.yaml` with `wifi_ssid`, `wifi_password`, `api_key` and `ota_password`. Anyone who reaches the native
API can move the gate: keep its encryption key.

```yaml
esphome:
  name: gate

esp32:
  board: esp32dev
  framework:
    type: esp-idf

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password

api:
  encryption:
    key: !secret api_key

ota:
  - platform: esphome
    password: !secret ota_password

external_components:
  - source: github://sebo-b/bust4@main
    components: [bust4]

bust4:
  tx_pin: GPIO21
  rx_pin: GPIO18
  role: tool
  tx_idle_at_boot: true  # the default with tx_pin + rx_pin

cover:
  - platform: bust4
    name: Gate
```

More entities: [gate-basic.yaml](../../examples/gate-basic.yaml) and the [reference](../reference/bust4.md).

## First test

1. On the bench, the TX prerequisite above.
2. On the control unit, watch the log: the hub logs the control unit it found and the reads of its entities.
3. With someone watching the gate, compare the state in Home Assistant with the gate, then try Stop, open and close.

## The generic Gate Console firmware

A prebuilt BusT4 Gate Console for the module: nothing about a particular installation is compiled in, and the
console owns the network (access point, settings, updates). The YAML behind it is
[gate-console-bidiwifi.yaml](../../examples/gate-console-bidiwifi.yaml); every option is in the
[reference](../reference/gate_console.md).

**Install.** Take the module off the control unit and connect it over USB. Either write a release's factory image
from offset 0 with esptool, or build the YAML with ESPHome 2026.11.0 or later and install it over the serial port:

```sh
esptool.py --chip esp32 write_flash 0x0 gate-console-bidiwifi.factory.bin
esphome run examples/gate-console-bidiwifi.yaml --device /dev/ttyUSB0
```

Flashing replaces the module's software; if you may want it back, take care of that first.

**First boot from a phone.** With no network saved, the module brings up the access point `gate-console-bidiwifi`
(password `gate_admin`). Join it from a phone; the sign-in sheet should open the console at `http://192.168.4.1/`,
and opening that address by hand does the same; until a network is joined it opens on the Device tab. On the access
point the WPA2 password is the login, so the console asks for no user name; on the home network it is not served at
all until a LAN login is set.

**Device tab** (every write there needs service mode):

| Setting | Effect |
|---|---|
| Wi-Fi network and password | the console switches to it at once and saves it only once it joined (a wrong password restores the previous network after about a minute; a restart before it joined comes back on the previous one) |
| LAN login | the user and password for clients on the home network; changing it logs out other open tabs |
| Access point password | 8–63 characters; restarting the access point so it takes effect drops its clients |
| AP fallback | the access point comes up by itself when the network is lost; available only after the password is changed from `gate_admin` |
| Language | the default for the page; a browser's own choice still wins |
| Firmware update | upload an `.ota.bin` image; see below |
| Reset this device | typed confirmation; erases the settings and the Wi-Fi credentials and starts again at first boot |

**Button and LED.** The button is SW_RESET (GPIO34, input-only with the module's external pull-up, pressed LOW); the
status LED is the green half of LED1 (GPIO2, active LOW — the red half may not be populated). A knock does nothing.

| Hold the button | LED while held | On release |
|---|---|---|
| under 5 s | unchanged | nothing |
| 5–10 s | solid | temporary access point, with the current password, for 15 minutes after its last client leaves |
| 10–30 s | fast blink | factory reset: settings and Wi-Fi erased, restart into first boot |
| over 30 s | off | nothing (a stuck button cannot wipe the unit) |

| LED at rest | Meaning |
|---|---|
| off | on the home network |
| solid | access point up |
| slow blink | no network and no access point |

**Updates.** The console's Device tab takes the `.ota.bin` image over HTTP (the image must be an application
image; nothing else is verified), in service mode, while the gate is not known to be moving. The firmware opens no
network OTA port and refuses `/update`. Plain HTTP on the LAN is accepted, as with every ESPHome web page, so a
login proves who uploads, not what: keep the LAN login and prefer the access point. While an upload runs the console
sends nothing else, a Stop included, until the device restarts.

**Safety.** Reads are free, every write needs service mode, and the console offers only spec-defined operations. It
can still move the gate: keep the gate in view whenever you send a motion command, and do not leave service mode on.

## What is untested

- The TX line's release through reset, a failed boot and power-off on this module.
- The hub's Home Assistant entities on this module (the Gate Console's plain build ran on it next to an HO7124: reads,
  open, close, Stop, OTA updates).
- The generic firmware on this module: first boot, button (GPIO34), LED, updates. It ran on an ESP32 devkit
  ([bench.md](bench.md#the-generic-firmware-on-a-devkit)).
- Which phones open the sign-in sheet by themselves, and whether the sheet appears again after the network is set.
