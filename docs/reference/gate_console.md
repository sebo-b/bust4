# `gate_console`: the Gate Console

A technician's web page and REST API under `/console/` on the [`bust4`](bust4.md) hub's bus: the control unit's
status, commands, menu and diagnostics, the receiver's remotes and settings, a live bus view and raw frames. The
API is in [rest-api.md](rest-api.md).

Open it at `http://<device>/console/`. Without `web_server`, `http://<device>/` redirects there; with `web_server`,
`/` is web_server's own page.

**Tested on hardware:** the plain build on a BiDi-WiFi module next to an HO7124 control unit and an OXILR receiver
(discovery, identity and status, the menu, diagnostics, the remote list and receiver configuration read, open, close
and Stop, OTA updates); the same reads next to an MC800 control unit; the plain build next to a receiver alone (remote
list, service mode, disable and enable); the generic firmware on an ESP32 devkit (first setup from a phone, the Device
tab, button and LED, upload). Everything else is untested on hardware; the README's [Status](../../README.md#status)
lists it.

- [Builds](#builds)
- [Options](#options)
- [Login and Host check](#login-and-host-check)
- [Service mode](#service-mode)
- [A console that owns the network](#a-console-that-owns-the-network)
- [Firmware update](#firmware-update)
- [Generic firmware](#generic-firmware)
- [Pages](#pages)
- [Sharing the bus with the hub](#sharing-the-bus-with-the-hub)

> **Safety.** The console can move the gate and change how it moves. Keep the gate in view whenever you send a
> motion command, and do not leave service mode on.

## Builds

ESP32, ESP-IDF, ESPHome 2026.11.0 or later. Include it next to the hub:

```yaml
external_components:
  - source: github://sebo-b/bust4@main
    components: [bust4, gate_console]
```

| Build | Example | Login | Network |
|---|---|---|---|
| Guest | [console-guest.yaml](../../examples/console-guest.yaml) | `web_server`'s `auth:` | as the YAML says |
| Plain | [console-plain.yaml](../../examples/console-plain.yaml) | the console's own `auth:` | as the YAML says |
| Plain, no login | [console-plain-noauth.yaml](../../examples/console-plain-noauth.yaml) | none (a compile-time warning) | as the YAML says |
| Standalone | [console-standalone.yaml](../../examples/console-standalone.yaml) | the access point's password there, a LAN login set on the Device tab | the console's (`manage_network`) |
| Standalone with web_server | [console-standalone-webserver.yaml](../../examples/console-standalone-webserver.yaml) | `web_server`'s `auth:` (required) is the LAN login for both pages | the console's |
| Generic firmware | [gate-console-bidiwifi.yaml](../../examples/gate-console-bidiwifi.yaml), [gate-console-devkit.yaml](../../examples/gate-console-devkit.yaml) | as standalone | the console's |

As a guest, the console sets `web_server: js_include:` to a link to itself on the stock page when the YAML has none
(a `web_server` that serves its page locally has no room for it).

## Options

| Option | Default | Meaning |
|---|---|---|
| `manage_network` | `auto` | `true`: the console owns the network ([below](#a-console-that-owns-the-network)); `auto` is `true` without `web_server`, `false` with it |
| `auth` | | `username`, `password`, `type: basic \| digest`, as `web_server`'s. Refused next to `web_server`, whose `auth:` is then the one login. Without `type` it is `basic`, with a warning |
| `raw_send` | `false` | Builds raw send in (`POST raw`, service mode), with a compile-time warning: any valid frame, protected registers included; only bootloader frames are never sent (spec [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)) |
| `languages` | `[en]` | `[en, pl]` embeds the Polish table too: the page takes the browser's language and a stored choice, and shows a selector when more than one table is built |
| `button` | | `manage_network: true` only: the [button](#button-and-status-led) |
| `status_led` | | `manage_network: true` only: a pin or an ESPHome output |

## Login and Host check

- The login is ESPHome's HTTP Basic or Digest over plain HTTP. Digest keeps the password off the wire but does not
  stop someone on the same network from replaying a captured request (no nonce freshness, the URI is the request
  header's): use it on a network you trust.
- Without any login the console answers only requests addressed to an IP address or `<name>.local` (a page elsewhere
  cannot reach it under a DNS name of its own). Standalone, POSTs must name its access point or station address or
  `<name>.local`. Guest and plain with a login take any name (a reverse proxy works).
- Standalone, five wrong LAN logins in a row lock the LAN login for 30 s for every LAN client (an open tab with an
  old password can do it again; the access point is not affected). Next to `web_server` its own login page has no
  such lock: ESPHome's stock `auth:` has none, and the console's lock counts only the console's tries.

## Service mode

One per device. It is needed for everything a remote or the unit's own buttons could not do: writes, remote
management, raw frames, Device tab writes, firmware updates. It ends on request, on restart, and after 30 minutes in which no
frame that needs it was sent and no setting was saved (reading, polling and refused requests do not keep it on).

## A console that owns the network

With `manage_network: true` the YAML needs `wifi: ap:` with a password (on the access point it is the console's
login) in its default mode, and `reboot_timeout: 0s` is advised. Refused: `safe_mode:` (it would run
`captive_portal` without the console; set `safe_mode: disabled: true`), `provisioning:`, `setup_priority:` on
`gate_console`, `captive_portal` and `web_server_base`, `ap_mode` other than the default, and IP forwarding or NAT
options. `captive_portal` is loaded so that a phone that joins the access point lands in the console. OTA rollback
is off (`enable_ota_rollback: true` is refused): it leaves marking a new firmware valid to safe mode, so without
safe mode every update would be undone at the next reset.

The **Device** tab (`GET settings`, `POST settings/...`, each write in service mode):

| Setting | Effect |
|---|---|
| Wi-Fi network | Tried at once and saved only once it joined; if it has not connected after 60 s the previous network is restored (nothing was saved). Without a previous network it is tried until it joins; a restart before that forgets it |
| LAN login | None set: the console is served on the access point only. An invalid replacement is refused and the old login kept; after a change, other open tabs ask for the new one |
| Access point password | 8-63 characters; the access point restarts when it is up |
| Fallback | The access point comes up when the network is lost; only with a password other than the YAML's |
| Language | The device's default; a browser's own choice still wins |
| Reset this device | `confirm=reset`: settings and Wi-Fi credentials erased, restart into first boot |

The first-boot access point stays until a network is joined, then until 15 minutes after its last client left; a
restart in that time ends it (the button or fallback bring the access point back).

Settings are stored on the device; no answer contains a password. `wifi`'s log tag is limited to INFO, as its CONFIG
lines show the access point's password; a YAML that raises the log level at runtime (a `logger.set_level` action)
shows it again.

## Firmware update

`POST /console/api/ota` with the OTA image (`.ota.bin`, not the factory image) as an `application/octet-stream`
body, from the Device tab. Taken in service mode, with the header, login and Host checks, all decided before the
device reads a byte of the body.

A refused upload has its reading side shut, so the device's server usually answers a bare 400 (a request without a
`Content-Length` gets 411); a refusal decided before any body byte was read comes back as the console's own JSON
`403`. The page checks service mode before it uploads and says what is missing. The image must start as an app image
(checked on the device); nothing more is checked beyond ESPHome's OTA backend, over plain HTTP on the LAN.

**While it uploads the HTTP server serves nothing else: the console cannot send a Stop until the device restarts.**

`POST /update` (ESPHome's own upload) is closed: claimed, answered 403 without a login check, and its connection's
reading side shut before any body byte. The generic firmware opens no network OTA port.

## Generic firmware

[gate-console-bidiwifi.yaml](../../examples/gate-console-bidiwifi.yaml) (BiDi-WiFi module) and
[gate-console-devkit.yaml](../../examples/gate-console-devkit.yaml) (ESP32 devkit) build the console as a prebuilt
image per board, with nothing about an installation compiled in. First boot brings up its own access point (password
`gate_admin`), the Device tab sets the rest. CI attaches the images to a `v*` tag's GitHub release and package and uploads them
as workflow artifacts on every push: `*.factory.bin` to write from offset 0 over USB (esptool), `*.ota.bin` for the
Device tab's update. Walkthrough: [BiDi-WiFi guide](../guides/bidi-wifi.md#the-generic-gate-console-firmware). Downloads:
[latest release](https://github.com/sebo-b/bust4/releases/latest), also in the repository's
[package](https://github.com/sebo-b/bust4/pkgs/container/bust4) (`oras pull ghcr.io/sebo-b/bust4:latest`).

### Button and status LED

| Hold the button | LED while held | On release |
|---|---|---|
| under 5 s | unchanged | nothing (a knock does nothing) |
| 5-10 s | solid | temporary access point, with the current password, until 15 minutes after its last client left |
| 10-30 s | fast blink | factory reset |
| over 30 s | off | nothing (a stuck button cannot wipe the unit) |

A button already held when the unit starts is ignored until it is released. At rest the LED is off on the home
network, solid while the access point is up, and blinks slowly with neither.

## Pages

### Settings (both roles)

A table of the devices on the bus (address, kind, product, hardware, firmware, as the Bus tab's scan read them; where
the bus speaks as the control unit, the receiver it serves), the picked device's settings below. The control unit is
picked first; the pick is remembered in the browser only. Picking a device reads its menu once if it was never read,
and the values of a menu of at most 16 entries with it, as one job.

- **Control unit:** its menu (below, Control unit). A second control unit's menu can be read and written the same way;
  the Stop, the commands and Diagnostics stay the first one's.
- **Receiver:** its configuration bits and PIN (below), then its information menu `00/0F`, read only; a receiver has
  no `00/10` menu (spec [§4.6](../../spec/4-dmp.md#46-menu-tree), [§6.1](../../spec/6-radio-receiver.md#61-identity)).
- **Power supply** (spec [§5.3](../../spec/5-registers.md#53-device-11-power-supply)): its menu `00/10`, asked with its
  profile `11`, read and written as the control unit's, with the same checks. Untested on hardware.
- **Any other kind of device:** no menu (spec §4.6); Read device data and Download report give its identity.

Each register shows who may read and set it, as the menu's flag bits say (spec §4.6, not tested). The editor writes
only what the installer can set (`20`), whatever else the bits say.

The register editor never writes the receiver's remote memory, learn mode, PIN or configuration word (they have their
own controls), nor anything else of device 0A or anything of device 00, whatever a menu offers.

### Receiver (both roles)

- **Remotes:** the list read from slot 0 until 8 empty slots in a row, as the hub reads it (once by itself when the
  tab opens and it was never read), or every slot on request, with each record's key, command and counter. Add by
  learning: listen, then store each remote heard afterwards (several per session), or store the first one at once,
  whole remote or one key as a Mode II command. Add by serial: the serial, the key (Mode I, or a Mode II channel with
  a command 1-15, by the hub's names where it has them) and the counter, at the first free slot or a chosen empty
  slot (spec [§6.3](../../spec/6-radio-receiver.md#63-remote-memory), [§6.7](../../spec/6-radio-receiver.md#67-mode-ii-command-numbers)).
  Edit a stored record's key, command and counter; enable/disable; remove. The list read and learning run as one job
  at a time that the page polls and can cancel; a list with a slot that got no answer ends `partial` and is not taken
  as the list. Every change needs service mode and is checked before any frame (serial at most `7FFFFF`, its top bit
  being the disable bit, spec [§9.5](../../spec/9-behaviour-notes.md#95-remotes-and-receivers); key 0 with no command,
  or 1, 2, 4 with a command 1-15; counter 0-65535). An edit, an enable/disable or a removal names a record of the last
  list read (slot and serial) and writes only if a fresh read of the slot still holds it; a store at a chosen slot
  writes only if a fresh read finds it empty. Each is read back, except a store at the first free slot, after which
  the list is read again. The receiver takes a counter that jumps forward (spec §6.3): store the remote's last counter
  or a lower one. Learning stores only once learn mode is confirmed off, and only reports inside the session's window
  count; while a session's end was not confirmed, nothing is stored or edited. A receiver that keeps 10-byte records
  gets no record from typed data at the first free slot (their model byte is `UNKNOWN`, spec §6.3). Adding by serial,
  editing and storing after listening are **untested on hardware**.
- **Receiver settings** (in Settings): the configuration bits of spec [§6.6](../../spec/6-radio-receiver.md#66-configuration-word-0a40) and
  the PIN of spec [§6.5](../../spec/6-radio-receiver.md#65-pin-keys-and-certificates), big-endian on the wire. A PIN set stores the PIN before
  PIN management goes on, a clear turns management off before the PIN, and the second write follows only once the
  first reads back, so a change cut short never leaves management on without the PIN asked for; after one the PIN
  shows as unknown until it is read. The PIN's value shows only in service mode, in the bus view too. Keys and
  certificates (spec §6.5): in service mode the settings read says whether each is set, never a value: their values
  are not kept, dumped or decoded, and not written. The bus view's hex and raw send's answers show the bytes as
  received, in and out of service mode, as anyone on the bus can read them; their decoded text never shows a value. The
  radio coding type `0A/41` (spec [§6.13](../../spec/6-radio-receiver.md#613-radio-code-configuration-0a41)) is shown
  read only. Untested on hardware.
- **Erase the receiver memory** (Remotes tab, spec [§6.12](../../spec/6-radio-receiver.md#612-delete-memory-0a20)):
  the stored remotes (`01`), the remotes and the keys (`02`) or everything (`FF`). Service mode and a typed word; the
  list shown goes at once. The receiver erases in the background and its reply proves nothing, so the console waits
  (5 s after `01`, 7.5 s otherwise), then reads slot 0 every 500 ms until it reads empty (`erased`), for at most 20 s
  (`not_erased`); then the list is read again. After `02` or `FF` the receiver settings show as unread and the PIN as
  unknown until read again, and the device reads its own configuration word again. On a real installation this erase needs the owner's approval. Untested
  on hardware.
- More than one receiver heard: the Remotes tab has a receiver picker. The pages show one receiver at a time; turning
  to another waits for the console's own work on the one shown, and reads that one from nothing again.

### Control unit (role `tool`)

- **Overview:** state, cause and fault code from the unit's events as they come (spec
  [§3.4](../../spec/3-dep.md#34-state-event), 7.1-7.3); a read of identity and command list once, then 04/01, 04/0F
  and the positions by 04/11's descriptor (spec [§4.5](../../spec/4-dmp.md#45-discovery), 8.1). The identity names
  the recognised product (spec [§5.1](../../spec/5-registers.md#51-device-00-standard)), and 04/01's flag bits 1, 3
  and 4 are decoded for HO7124, raw otherwise (spec [§8.1](../../spec/8-diagnostics.md#81-automation-status-0401)).
  A modular unit's module masks are shown by module name (spec §8.1); a status whose last result or advanced
  diagnostic is one of the obstruction codes gives a hint that it usually means an obstruction (spec [§7.4](../../spec/7-enumerations.md#74-advanced-diagnostic)): a grouping of codes, not a reading of the unit. The last diagnostic is the last state event
  heard with a fault code, or with a search failure, error or warning state (spec
  [§7.1](../../spec/7-enumerations.md#71-automation-state), 7.3); it stays until the next one. Positions are not
  broadcast (spec §3.4), so while the tab is shown the page reads 04/01, 04/0F and the positions once after each new
  state event and every 2 s while the gate moves; an idle gate gets no read.
- **Commands:** only the unit's own 04/08 list. The ordinary run commands are free; 1B, 1C and anything else the list
  has need service mode and the code typed again. Hold-to-run (spec [§3.3](../../spec/3-dep.md#33-hold-to-run)) the
  same, untested; HO7124 and WIDES do not support it. Go to position: one 04/0F SET (spec
  [§5.2](../../spec/5-registers.md#go-to-position-040f)), only where the unit's GET answered, in service mode, the
  target typed again, showing whether movement followed; **untested on hardware**.
- **Settings:** the menu `00/10` read on request (once by itself when the device is picked and it was never read) and
  walked one section at a time as a job, or all of it with the dump: each register's
  descriptor and value, never a value whose read has side effects or a secret. A write needs service mode, a register
  the menu offers for editing (spec [§4.6](../../spec/4-dmp.md#46-menu-tree)), a value the descriptor allows, checked
  before any frame, and is read back, after a refusal too (spec [§4.3](../../spec/4-dmp.md#43-status-codes)), except
  a trigger's. Dangerous registers, triggers and menu actions need the value typed again, and a trigger takes 1 only
  (spec §5.2). The menu's actions 04/0A (device search), 0B (position learning: the gate moves) and 0C (erase) the
  same way, with spec §9.1's warning in the question; 0B takes 1 only, so no SET 00 abort. 04/11 and 13 are never
  written here, raw send only, and 04/0F only through go to position (spec §5.2, §9.1).
- **Diagnostics:** 04/DA, D0, D1, D2 decoded as far as chapter 8 goes, every field shown since the descriptors'
  layout is not published, the rest shown raw. Each BlueBus device gets one status by spec
  [§8.3](../../spec/8-diagnostics.md#83-bluebus-devices-04d0)'s reduction (not present, stand-by, not working, in error,
  on or off, no beam state, or the slave's state); on a unit recognised as HO7124, D2 words 5, 6, 8 and 9 show as a
  share of the converter's range (spec [§8.5](../../spec/8-diagnostics.md#85-hardware-values-04d2)). A fault log entry
  with an obstruction code carries the same hint as the Overview. Product-specific bytes stay raw.
- **Self-test** (Diagnostics, spec [§5.2](../../spec/5-registers.md#self-test-04de)): 04/DE's result (not run,
  measuring, passed, failed) read on request; Start self-test sends one SET of 04/DE with no data, in service mode
  with a typed word, then reads the result until it is in. The unit holds the test back while a manoeuvre runs; the
  gate does not move. On a real installation it needs the owner's approval. Untested on hardware.
- **Power supply** (Diagnostics, spec [§5.3](../../spec/5-registers.md#53-device-11-power-supply)): for each power
  supply the bus scan heard (WHO `11`), its registers `01`-`15` read on request with their descriptors, the status
  and battery type by the spec's lists, the voltages (`12`) and battery temperature (`13`) raw. Reset counters (`08`)
  is never read, model provisioning (`11`) never written. Untested on hardware.
- **Device report** (top of Settings: Read device data, Download report): a text dump of everything read, for diffing (without the MAC 00/07 and the product code 00/20, which the
  page shows). A receiver's dump also holds its remote list as last read on the Remotes tab, one record per slot.

### Device

The firmware build, how long the device has run, its memory (free now, the lowest since start, the largest free
block) and the bus counters (frames received, sent, bad, requests without a reply). These are the device's own
values: reading them sends nothing on the bus. In a build where the console owns the network, its settings follow
([A console that owns the network](#a-console-that-owns-the-network)).

### Bus

Every frame on the bus, decoded (spec chapters 2-4), secret values masked outside service mode; with `raw_send`, a
raw frame typed in hex.

### The Stop

The page's Stop button sends the exact Stop (spec §3.2) to the control unit; before one is known, to the one node
heard sending state or movement events (spec §3.4-3.5), and to nobody when none or several are.

## Sharing the bus with the hub

The hub's receiver client and the console's never run at once: the console refuses a receiver operation while the hub
runs or has queued one (`receiver_busy`), and the hub holds its own list and configuration reads and refuses its
receiver writes (`busy, the Gate Console is using the receiver`) while the console runs one. A whole list or a word
the console read is shown by the hub's entities too; after a console write to the remote memory the hub reads its own
list again.

The control unit the same way: the console refuses its reads and writes while the hub runs or has queued one
(`cu_busy`); the hub holds its boot, reconnect and `read_parameters` reads and refuses its register writes (`busy, the
Gate Console is using the control unit`) while the console runs one. Run commands and the Stop never wait. What the
console reads or writes shows on the hub's entities of the same registers; a register read before the hub lost the
unit is not written, nor kept when the unit was lost while it was read.
