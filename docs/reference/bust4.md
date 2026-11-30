# `bust4`: the ESPHome hub

The `bust4` component puts an ESP32 on a BusT4 bus: a hub (`bust4:`) that owns the bus and its roles, and entity
platforms (`platform: bust4`) for the control unit's gate and the radio receiver's remotes. Wiring and first tests
are in the [guides](../guides/); the technician's web page is the separate [`gate_console`](gate_console.md).

- [Requirements and installation](#requirements-and-installation)
- [Hub options](#hub-options)
- [Roles](#roles)
- [Triggers](#triggers)
- [Actions](#actions)
- [Receiver entities](#receiver-entities-both-roles)
- [Control-unit entities](#control-unit-entities-role-tool)
- [Register entities](#register-entities-role-tool)
- [Simulator](#simulator-host-platform)
- [Threading](#threading)

> **Safety.** BusT4 can move a gate and can erase its configuration. Read spec
> [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation) before transmitting anything,
> and keep the gate in view whenever the ESP may send a command.

## Requirements and installation

- ESP32 with the ESP-IDF framework, or the ESPHome host platform with the simulator (tests only).
- ESPHome 2026.11.0 or later: both components refuse their configuration on an older version. CI compiles everything
  on 2026.11.0; the development version is not in CI.

```yaml
external_components:
  - source: github://sebo-b/bust4@main
    components: [bust4]          # add gate_console for the console
```

To work from a clone:

```yaml
external_components:
  - source:
      type: local
      path: path/to/bust4/components
```

Examples: [gate-basic.yaml](../../examples/gate-basic.yaml) (a control unit's gate as a cover, sensors and buttons),
[oxilr-receiver.yaml](../../examples/oxilr-receiver.yaml) (a receiver with no control unit, the ESP plays the control
unit), and the end-to-end test vehicles [gate-host-sim.yaml](../../examples/gate-host-sim.yaml) and
[oxilr-host-sim.yaml](../../examples/oxilr-host-sim.yaml).

## Hub options

| Option | Default | Meaning |
|---|---|---|
| `pin` | | Single wire: open-drain with the internal pull-up, UART TX and RX on one pad |
| `tx_pin`, `rx_pin` | | Separate lines, as on an interface with its own line driver |
| `uart_num` | `1` | ESP32 UART (0-2) |
| `role` | `tool` | `tool` (address 50 90, spec [§2.3](../../spec/2-link-layer.md#23-addressing)) or `control_unit` (00 03, spec §2.3) |
| `automation_type` | | Role `control_unit`: the automation type answered to the receiver's type request (spec [§6.10](../../spec/6-radio-receiver.md#610-receiver-start-up)) |
| `receiver_address` | `0x000A` | The receiver: one device, not a broadcast or wildcard address (spec §2.3) |
| `control_unit` | discovered | Role `tool`: the control unit's address. Omitted, it is discovered (spec [§4.5](../../spec/4-dmp.md#45-discovery)) from the type-04 nodes that answer from one device's address (spec §2.3) |
| `tx_idle_at_boot` | on with `tx_pin` + `rx_pin` | TX is driven to its idle level from a static initializer, before setup and safe mode, so the line stays released while ESPHome starts (spec [§1.1](../../spec/1-physical-layer.md#11-logic-level-bus)) |
| `simulator` | `false` | Host platform only: `true` or `with_control_unit` (role `control_unit`), `swing`, `sliding` or `barrier` (role `tool`, a simulated control unit next to the receiver) |

Every frame starts with a break, a `00` at 9600 baud (spec [§2.1](../../spec/2-link-layer.md#21-break)).

## Roles

### `tool`

The ESP is a tool on the bus next to a control unit (address 50 90). It finds the control unit, reads what its
entities need, sends commands when an entity is used, and listens to the receiver's keys.

### `control_unit`

The ESP takes the place of a control unit for a receiver on a bus with **no** control unit (address 00 03, only the
factory default, spec §2.3).

1. It listens 12 s, longer than the receiver's start-up search period (spec §6.10), and sends one probe in that
   window: a type request from the tool address 50 90 (spec §2.3, §4.5).
2. After the window it answers the receiver's type request and sends the state (spec §6.10,
   [§3.4](../../spec/3-dep.md#34-state-event)).
3. If anything answers the probe, from whatever address, another control unit sends from 00 03, or any other node
   sends a state or movement event (spec §3.4, [§3.5](../../spec/3-dep.md#35-movement-event)), it transmits nothing
   more until it restarts and `on_refused` fires.

The probe is a check, not proof of a bare bus: use this role only where no control unit is connected.

## Triggers

| Trigger | Variables |
|---|---|
| `on_key` | `event` (`press`, `hold`, `release`), `mode2`, `value`, `duration_ms` |
| `on_remotes` | `remotes`: the records read |
| `on_learned` | `record`, `slot`: always -1, the receiver picks the free slot |
| `on_message` | `message`: a short text per notable event |
| `on_refused` | (role `control_unit`: a control unit was heard, the hub transmits nothing more) |

## Actions

| Action | Arguments |
|---|---|
| `bust4.read_remotes` | |
| `bust4.learn` | `command:` Mode II command number 1-15, or 0 or `mode1: true` for Mode I; a lambda's value outside 0-15 is refused when it runs; `duration:` (default 60 s). The remote is stored only once learn mode is confirmed off |
| `bust4.learn_stop` | |
| `bust4.remove_remote` | `slot:` or `remote:` (a remotes select of the same hub) |
| `bust4.set_remote_enabled` | `slot:` or `remote:`; `enabled:`, omitted toggles what the receiver holds |
| `bust4.set_state` | `state:` (role `control_unit`: the state sent to the receiver) |
| `bust4.read_parameters` | Reads the register entities again |
| `bust4.simulate_key` | Simulator: `value:`, `mode2:`, `hold_ms:` |
| `bust4.simulate_remote` | Simulator: `serial:` |
| `bust4.simulate_control_unit` | Simulator: a control unit joins the bus; `present: false` makes it fall silent, `after_status: true` answers one more 04/01 first |
| `bust4.simulate_receiver` | Simulator: `refuse_config_writes:`, `apply_refused:`, `silent_ms:`, `set_budget:` |

## Receiver entities (both roles)

Details and YAML: [receiver guide](../guides/receiver.md).

- **`select`** `type: remotes`: one row per stored record, `SERIAL [function]`, with `function_names:` (Mode II
  command number to name) and `mode1:` (name for whole-remote records). ESPHome sends a select's options with the
  entity list, so a native-API client sees new options only when it (re)connects; MQTT users re-send discovery in
  `on_remotes`.
- **`event`**: remote keys (spec [§3.6](../../spec/3-dep.md#36-radio-key-events)): one event per press, hold and
  release, type `<press|hold|release>_<mask|cmd>_<n>` with the Mode I mask or Mode II command number in decimal;
  `keys:` limits it to those numbers; nothing is sent on the bus.
- **`switch`** `receiver_config:`: one bit of the configuration word 0A/40 (spec
  [§6.6](../../spec/6-radio-receiver.md#66-configuration-word-0a40)), by bit number or snake_case feature name from the
  spec table, bit 8 excluded; on = enabled = bit cleared. The word is read at start only when such a switch exists
  (after the listen window in role `control_unit`), and again on the receiver's next frame after it failed to answer.
  A change is read, write, read back, and the switch shows the word read back; never restored. Only bits a switch owns
  are written, and while one changes nothing else may program the receiver (spec
  [§4.4](../../spec/4-dmp.md#44-basic-access)).

## Control-unit entities (role `tool`)

Refused in role `control_unit`.

| Entity | What it shows or does |
|---|---|
| `cover` | Open, close, stop as run commands 03, 04 and the exact Stop 02 (spec [§3.1](../../spec/3-dep.md#31-run-command)-3.2). Where the unit answers `04/0F` with 6 bytes (spec [§5.2](../../spec/5-registers.md#52-device-04-control-unit)), also a target position in tenths of a percent for each leaf (**untested on hardware**); the state still reports only the endpoints: open, closed or moving |
| `sensor` `type: position` | % of 04/11's descriptor range (spec §4.5): where the descriptor puts the value, not the gate's travel; `index:` per leaf |
| `text_sensor` `type: state` | The state (spec [§7.1](../../spec/7-enumerations.md#71-automation-state)) |
| `text_sensor` `type: last_manoeuvre` | 04/01 byte 2 (spec [§8.1](../../spec/8-diagnostics.md#81-automation-status-0401)) |
| `binary_sensor` `type: moving` | |
| `button` `command:` | An ordinary run command 00-07 or 0B-1A by snake_case name from spec [§3.2](../../spec/3-dep.md#32-commands), or as two hex digits in a string, `"0B"` or `"0x0B"`; a YAML number is refused |

**Reads.** At start and after a reconnect the hub reads only what its entities need: the command list 04/08 (cover,
buttons), 04/01 (cover, state, last manoeuvre, moving), 04/0F (a cover that takes a target position, spec §5.2),
04/11 with its descriptor (position). Then it only listens to state and movement events (spec §3.4-3.5): no polling.

**Discovery.** Without `control_unit:` the hub asks who is on the bus (WHO, spec §4.5) at start. When no unit
answers, discovery runs again only on an event from a control unit (sender 04, spec §3.4), at most once per 60 s; one
cut short by a Stop does not count.

**One control unit per bus.** The hub, its entities and the console work with one control unit: the one
`control_unit:` names, else the first one found. A bus with several control units is not supported; set
`control_unit:` to the one this device controls.

**Commands fail closed.** Until 04/08 was read only the exact Stop goes, and a command not in the list is refused.
Before discovery has found the unit, a Stop goes to the one node whose state or movement events are heard (spec
§3.4-3.5; a broadcast or wildcard source is no node, spec §2.3), and is not sent when none or several are. Every
command is followed by a 04/01 read (spec [§9.2](../../spec/9-behaviour-notes.md#92-commands)); with an
indexed 04/11 and a position sensor, the end of the manoeuvre the command started also reads 04/11 once, since a
movement event has no index (spec §3.5).

**Stop first.** A Stop goes before any other frame waiting to be sent and drops motion commands still waiting; at most
4 commands wait for their read-back, more get `busy`.

**A unit gone.** A request with no reply marks the control unit gone: its waiting motion commands are dropped, its
entities show no state (`unavailable` for texts; a cover keeps its last state) until a frame from it is heard again;
then, and after any other failed read, the reads run again once.

**Cover state.** Open and Closed (spec §7.1) are the endpoints; while the gate moves the cover shows opening or
closing and not closed, and any other state, a stop or a finished partial open included (spec §3.4), keeps what it
showed. Before the first read the cover shows ESPHome's default (open, idle): the native API has no unknown cover
state.

## Register entities (role `tool`)

`platform: bust4`, `register:` of device 04, `index:` for an indexed register (spec §4.4).

| Entity | Register |
|---|---|
| `number` | A range |
| `select` | A list: its items as options, the unit's own text or the spec's names; the wire value is the item, or its position for a list by index |
| `switch` | Exactly two values: off is a range's minimum or a list's first item, on its maximum or second item |
| `sensor` | A range's value, or a list's wire value, read-only |

- **From the descriptor only.** Size, range, step, scale, list and unit come only from the register's descriptor read
  from the unit (spec §4.5), a virtual position (type 25) through the unit's 04/10; the YAML names the register,
  nothing else. ESPHome cannot set a unit at run time, so the descriptor, unit included, is logged when read, not put
  on the entity; nor a sensor's precision: set `accuracy_decimals` in the YAML.
- **Refused at config time:** other devices than 04, 04/11 and 04/13 (spec
  [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)), menu headings (spec §5.2),
  and registers that are `DANGER`, never read, secret or need request data; for `number`, `select` and `switch` also
  04/DE, whose SET starts the self-test (spec [§5.2](../../spec/5-registers.md#self-test-04de)).
- **A descriptor that does not fit** (a number on a list, a switch on more than two values, an action, diagnostic or
  text register, a wrong or missing `index:`): the entity shows no value, its value is not read, and a log line says
  what the register is.
- **Reads.** At start and after a reconnect, after the command list and status: the descriptor, then the value at each
  configured index; `bust4.read_parameters` reads them again. A change elsewhere (the unit's own menu, another tool)
  shows only then.
- **Writes.** A number, select or switch makes the hub read the command list and the menu (spec
  [§4.6](../../spec/4-dmp.md#46-menu-tree)): it writes only a register the menu offers for editing and not as an action;
  any other, and every one while the menu is not read, shows its value and takes no write. A write is checked against
  the descriptor (a number: only a value one raw value shows exactly), sent once (one SET, never repeated) and its
  index read back, also after a refusal (spec [§4.3](../../spec/4-dmp.md#43-status-codes)) and after a SET without
  acknowledgement; the entity shows the value read back, or none while it is not known.
- **Refused writes**, with a message: before the command list was read, while the control unit is gone, before the
  register was read again after a reconnect, and while another write runs, a receiver write included (`busy`).
  Nothing is written at start or restored. The hub may SET only the registers of its number, select and switch
  entities.
- A register entity shows no state while the unit is gone or not read again since it came back. A select's options
  and a switch's two values are those of the first descriptor read: a later one that differs leaves the entity
  without a state until a restart. A native-API client that listed the entities before the descriptors were read sees
  their range and options when it reconnects.

**A write changes how the gate moves: test every change with someone watching the gate.**

## Simulator (host platform)

`simulator:` replaces the bus with the library's simulated control unit and receiver; nothing is wired and nothing
can move. It shares the library's reading of the spec, so it shows that the parts agree with each other, not with
real hardware. See the [bench guide](../guides/bench.md) and the `bust4.simulate_*` actions above.

## Threading

The bus and its roles run on their own task; actions queue commands to it, and triggers and entities run on the main
loop. In role `control_unit` a list read waits until the listen window is over; receiver writes (add, remove, enable)
are refused with a message (`not ready`) during it, and (`busy`) while another one runs; a new add replaces a running
one.

With [`gate_console`](gate_console.md#sharing-the-bus-with-the-hub) in the same YAML, the hub and the console take
turns on the receiver and the control unit.
