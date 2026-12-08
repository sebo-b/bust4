# Changelog

## Unreleased

- Spec 4.2, 4.5, 5.2: MC800 firmware `CHA00b` answers GET `04/2B` and `04/8D` with `end` one too high, INFO `04/DE`
  with `F2`, and GET `04/DE` with 2 bytes, one per stage.
- Library: a single final reply whose data length is the descriptor's size passes despite a wrong `end`, so those two
  registers read (a menu section or dump stopped at them with `no_reply`); `04/DE` is read after an `F2` INFO.
- Gate Console: the self-test page shows a 2-byte result per stage, not decoded.

## 1.0.1 (2026-11-30)

- Gate Console: `/` opens the console in the plain build without `web_server` (it answered 404).
- The firmware images are also published as the repository's package on ghcr.io; the guides link the latest release.

## 1.0 (2026-11-30)

The first release. What has run on hardware is listed in the README's [Status](README.md#status); everything else has
run only in the host tests and against the simulator.

- **Specification** (`spec/`): physical and link layer, DEP commands and events, DMP register access, descriptors and
  menus, registers, radio receiver, enumerations, diagnostics, behaviour notes; machine-readable tables.
- **Library** (`lib/`, C++17): frame codec and deframer; DMP and DEP messages, descriptors, receiver records, names and
  product recognition generated from the spec's tables; a never-send safety floor; a sans-I/O bus engine with the Stop
  first, echo filter, reply matching, paged reads and a blocking adapter; control-unit and receiver clients, a key
  tracker, and a control-unit emulator for a receiver alone; the Gate Console service. A simulator for tests.
- **ESPHome `bust4`**: a hub in role `tool` (cover with go to position where the unit has it, position, state, last
  manoeuvre, moving, command buttons, register entities read and written through their descriptors) or role
  `control_unit` (a receiver without a control unit, with a listen window and a refusal on any control unit heard);
  remote keys as triggers and event entities; remote list, learning, removal, enable and disable; receiver
  configuration switches.
- **ESPHome `gate_console`**: a technician's web page and REST API, in English and Polish, with service mode for
  every write:
  - **Overview:** state, cause and fault code from the unit's events, identity and status, module masks by name (spec
    8.1), positions, the last diagnostic event (spec 7.1, 7.3) and an obstruction hint (spec 7.4).
  - **Commands:** the unit's own command list, hold-to-run, and go to position (`04/0F`, spec 5.2) where
    the unit has it.
  - **Settings by device:** a table of the devices on the bus; the control unit's menu, a receiver's configuration
    bits, PIN (spec 6.5) and information menu, any other device's menu (a power supply's, spec 5.3). Writes checked
    against the descriptor and the menu's flag bits (spec 4.4-4.6) and read back; a help line per register and per
    receiver configuration bit, a search box, and a device report per device.
  - **Diagnostics:** `04/DA`, `D0`-`D2` decoded as far as chapter 8 goes, one status per BlueBus device (spec 8.3),
    the self-test `04/DE` (spec 5.2), and the power supplies' registers (spec 5.3).
  - **Remotes:** the list with a counter column, a receiver picker, add by typed serial, key and counter, edit,
    learning (also by listening), removal, enable and disable, and erasing the receiver memory (spec 6.3, 6.4, 6.7,
    6.12); whether each key and certificate is set, never its value (spec 6.5), and the coding type (spec 6.13).
  - **Bus view and raw send**, and a console that owns the network: access point, Device tab (network, login, uptime,
    memory, bus counters), firmware upload, button and status LED.
- **Generic firmware** for the BiDi-WiFi module and an ESP32 devkit; CI attaches the images to each release.
- Guides for a control unit's header, the BiDi-WiFi module, a radio receiver and bench setups.
