# ESP32 and a radio receiver

> Facts come from spec chapters 1, 2, 3.6 and 6 and from the repository's examples. The wiring section was
> measured on a bench with an OXILR receiver; anything marked *untested* has not been checked on hardware.

The `bust4` component works with a BusT4 radio receiver in two roles:

| Role | Where | Address (spec [§2.3](../../spec/2-link-layer.md#23-addressing)) |
|---|---|---|
| `control_unit` | A receiver with no control unit: the ESP takes the control unit's place | `00 03` |
| `tool` | A receiver in a control unit's socket: the ESP listens next to the control unit | `50 90` |

Both roles turn the receiver's key frames into presses, holds and releases, read and edit its remote memory and its
configuration word. The receiver is expected at `00 0A` (spec §2.3); `receiver_address:` changes that.

> **Safety.** In role `tool` the receiver shares the bus with a control unit that moves a gate. Remote management
> changes which remotes can operate it. Read spec
> [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation) before transmitting anything.

## What you need

- A BusT4 radio receiver (measured: OXILR) and an ESP32.
- Role `control_unit`: a 5 V supply for the receiver, a diode and a 10 kΩ resistor
  ([wiring](#wiring-a-receiver-on-one-gpio)).
- Role `tool`: an ESP32 already on the control unit's header ([cu-header.md](cu-header.md),
  [bidi-wifi.md](bidi-wifi.md)).

Every option, trigger, action and entity is in the [reference](../reference/bust4.md); the component is included as
shown [there](../reference/bust4.md#requirements-and-installation).

## Role control_unit: a receiver alone

A receiver that is not yet bound looks for a control unit with a type request every 10.5 s and binds to whoever
answers (spec [§6.10](../../spec/6-radio-receiver.md#610-receiver-start-up)). In this role the ESP answers it:

1. **Listen window.** For 12 s after start, longer than that search period, the ESP sends nothing from `00 03`.
   It sends one probe in that window, a type request from the tool address `50 90`
   (spec [§4.5](../../spec/4-dmp.md#45-discovery)); a control unit answers it, from whatever address it was given
   (`00 03` is only the factory default, spec §2.3).
2. **Refusal.** Any answer to the probe, or a frame from `00 03` that the ESP did not send, means a real control unit
   is on the bus. The ESP then transmits nothing more until it restarts: `on_refused` fires, and every receiver action
   answers with a message. A state or movement event from any other address (spec
   [§3.4](../../spec/3-dep.md#34-state-event), §3.5) refuses too. The probe is a check, not proof of a bare bus: a
   control unit that misses it and stays silent through the window goes unnoticed until it sends from `00 03` or sends
   an event. Use this role only on a bus you know has no control unit.
3. **Running.** After the window the ESP answers the receiver's type request with `automation_type` and sends it the
   state given with `bust4.set_state` (spec [§3.4](../../spec/3-dep.md#34-state-event)): when it changes, after each
   type request and every 60 s. A bidirectional remote's status key shows the last state the receiver heard
   (spec [§6.11](../../spec/6-radio-receiver.md#611-status-key-on-bidirectional-remotes)).

List reads and the configuration word wait until the window is over; receiver writes asked for during it are refused
with `not ready`.

### Wiring: a receiver on one GPIO

The receiver's own SM socket, numbered as in spec [§1.3](../../spec/1-physical-layer.md#13-receiver-sm-socket):
**viewed from the solder side of the receiver, antenna end on the left** (seen from the mating side it is mirrored).
Pin 7 +5 V, pin 8 RX into the receiver, pin 9 TX out of it, pin 10 GND. This is not a control unit's header: the
numbers match but the signals do not (spec §1.3). Without a control unit, TX and RX must share one pulled-up line
(spec [§1.1](../../spec/1-physical-layer.md#11-logic-level-bus)).

Measured on an OXILR, receiver powered from 5 V:

```
 SM socket                                  ESP32
                     3.3 V
                       |
                     10 kΩ
                       |
 pin 8  RX  -----------+------------------- GPIO (pin:)
                       |
                       | anode
                     __|__
                     \   /   diode, pointing to pin 9
                      \ /
                     --+--
                       | cathode
                       |
 pin 9  TX  -----------+

 pin 10 GND ------------------------------- GND
 pin 7  +5 V ------ 5 V supply of the receiver
```

- One node: socket pin 8, the GPIO, the pull-up and the diode's **anode**. The diode's **cathode** goes to pin 9 and
  nothing else. The receiver pulls the node low through the diode; its 5 V high on pin 9 is blocked. Never join pins 8
  and 9 directly: that puts the receiver's 5 V high on the ESP pin.
- Pin 10 to the ESP's ground.
- Pull-up on the node to **3.3 V**; the receiver accepted a 3.3 V high on pin 8.
- One ESP32 GPIO directly on the node, open-drain with its input enabled, UART TX and RX on that pad: `pin:` in the
  YAML.
- *Untested:* a receiver that does not accept 3.3 V: node at 5 V and a BSS138-type bidirectional shifter to the
  GPIO.

```yaml
bust4:
  pin: GPIO21          # single wire, open-drain, with the internal pull-up
  role: control_unit
```

#### Pull-up margin

Measured on a bench. Soak, the receiver a few cm away: a slot read every 50 ms, about 2,400 reads in 2 minutes, counting
timeouts, bad frames and bad echoes of our own frames. Capacitors added from the node to GND to load the line.

| Line | Timeouts | Bad frames / bad echo |
|---|---|---|
| ESP internal pull-up only (about 45 kΩ) | 0 | 0 / 0 |
| Internal only + 220 pF | 0 | 2 / 0 |
| Internal only + 470 pF | all reads | 0 / 0 |
| 10 kΩ to 3.3 V (+ internal) + 470 pF | 0 | 0 / 0 |

With 470 pF the ESP still read its own echo intact, but the receiver stopped decoding our frames: its input needs a
higher high level than the ESP's. Every run had 1–3 retries per about 2,400 reads, all successful. The internal
pull-up alone fails from about 220 pF, only 5–10 times the stray capacitance of a short wire, so **add an external
10 kΩ to 3.3 V** unless the wire is very short.

The full example is [oxilr-receiver.yaml](../../examples/oxilr-receiver.yaml).

## Role tool: next to a control unit

The receiver sits in the control unit's socket; the ESP is on the control unit's header (wiring:
[cu-header.md](cu-header.md), [bidi-wifi.md](bidi-wifi.md)). Key frames are addressed to `00 FF`
(spec [§3.6](../../spec/3-dep.md#36-radio-key-events)), so the ESP hears every key the receiver reports. The ESP
does not send states to the receiver: the control unit does. Remote management and the configuration word are
requests from `50 90` to the receiver. In this role only the Gate Console's reads ran on hardware.

```yaml
bust4:
  tx_pin: GPIO21
  rx_pin: GPIO18
  role: tool
```

## First test

1. Role `control_unit`: watch the log for the 12 s listen window. With no control unit on the bus the hub then
   answers the receiver and reads the remote list; `on_refused` means it heard a control unit and stays silent.
2. Press a stored remote's key: the event entity (or `on_key`) shows a press and, on letting go, a release.
3. Learn, disable, enable and remove a spare remote with the actions below, and check the remotes select.

## Keys

A key frame carries a Mode I key mask (`01`, `02`, `04` for channels 1–3) or a Mode II command number (1–15), repeats
about every 1.05 s while the key is held, and ends with a release (spec §3.6,
[§6.7](../../spec/6-radio-receiver.md#67-mode-ii-command-numbers)). The hub turns this into press, hold (no release
1.6 s after the press) and release. Both `on_key` and the event entity report the same actions; neither sends
anything on the bus.

### Keys to actions

```yaml
bust4:
  on_key:
    - if:
        condition:
          lambda: 'return event == "press" && value == 1;'  # key 1: Mode I mask 01 or Mode II command 1
        then:
          - logger.log: "key 1 pressed"
```

`on_key` variables: `event` (`press`, `hold`, `release`), `mode2` (true for a Mode II command number), `value` (the
mask or command number), `duration_ms` (on release, since the press).

### Event entity

```yaml
event:
  - platform: bust4
    name: Remote
    keys: [1, 3]   # optional: only these masks or command numbers
```

One event per action. ESPHome events carry only a type, so the key is in it:
`<press|hold|release>_<mask|cmd>_<n>`, `n` in decimal: `press_mask_1`, `hold_cmd_3`, `release_mask_4`. Without
`keys:` the types are every mask of spec §3.6 and every command number of spec §6.7; with it, only those whose
number is listed. `keys: [1, 3]` passes mask `01` and commands 1 and 3, not mask `04`: list `4` too for Mode I
channel 3.

## Remotes

```yaml
select:
  - platform: bust4
    id: remotes
    name: Remotes
    type: remotes
    function_names:
      1: key 1
      3: key 3
    mode1: all keys
```

The select lists the receiver's stored records (spec [§6.3](../../spec/6-radio-receiver.md#63-remote-memory)), one
row per record: `SERIAL [function]`, with `, disabled` for a disabled record. It is filled by a list read: at start
(after the listen window in role `control_unit`), after every change, and on `bust4.read_remotes`. Reading takes
about 0.3 s per slot (spec §6.3).

| Action | What it does |
|---|---|
| `bust4.learn` (`command:` 1–15, or `mode1: true`; `duration:`) | Learn mode (spec [§6.4](../../spec/6-radio-receiver.md#64-learn-mode)): the first unstored remote pressed is stored, as Mode II with that command number or as Mode I for the whole remote, at the first free slot |
| `bust4.learn_stop` | Ends learn mode |
| `bust4.remove_remote` (`slot:` or `remote:` the select) | Erases the record |
| `bust4.set_remote_enabled` (`slot:` or `remote:`; `enabled:`, omitted toggles) | Disables or enables the record; it stays in its slot (spec [§9.5](../../spec/9-behaviour-notes.md#95-remotes-and-receivers)) |

Receiver writes run one at a time: another one asked for meanwhile gets `busy` (a new learn replaces a running one).
Results come as `on_message` texts, for example `added 123456 key 1`, `removed 123456 [key 1]`.

## Configuration switches

```yaml
switch:
  - platform: bust4
    name: Stop on release
    receiver_config: stop_exactly_on_key_release   # or the bit number, 1
```

One switch per bit of the configuration word `0A/40` (spec [§6.6](../../spec/6-radio-receiver.md#66-configuration-word-0a40)).
`receiver_config:` takes the bit number or the feature's name from the spec §6.6 table in snake_case:
`radio_repeater`, `stop_exactly_on_key_release`, `repeat_received_codes_on_the_bus`, `receive_codes_from_the_bus`,
`authorisation_groups`, `block_enrolment_by_old_and_new_remote_key_sequence_near_the_receiver`,
`block_enrolment_by_enable_code_copied_from_a_stored_remote`,
`block_enrolment_by_a_remote_pre_loaded_with_this_receiver_s_certificate`, `disable_rolling_code_window_check`,
`only_accept_remotes_with_their_original_factory_code`, `disable_priority_management`. Bit 8, PIN management, is not
offered: it belongs to the PIN (spec [§6.5](../../spec/6-radio-receiver.md#65-pin-keys-and-certificates)).

- The word is active low: switch **on = feature enabled = bit cleared** (spec §6.6).
- The switch shows only what was read from the receiver: the word is read at start (after the listen window in role
  `control_unit`) when at least one such switch is configured, and not at all otherwise. After a failed read, or a
  receiver operation that got no reply (the receiver may have been replaced), the word is read again on the
  receiver's next frame: once at once, then at most once a minute until a read goes through. Nothing is restored or
  assumed, and nothing is written at start. A word that is not exactly 2 bytes (spec §6.6) leaves the switch as it was,
  with a message, and is never the base of a write.
- Turning a switch reads the word, changes that one bit, writes it and reads it back; the switch then shows the word
  read back, also when it differs from the one written (then with a message). A refused or failed write leaves a
  message (`setting: ...`) and the switch shows the word as the receiver holds it: a refusal can still have changed it
  (spec [§4.3](../../spec/4-dmp.md#43-status-codes)). Writes follow the receiver-write rules above (`not ready`,
  `busy`, and nothing after a refusal); before the word was first read they are refused with
  `setting: not read yet`.
- Only a hub with such a switch may write `0A/40` at all, and only the bits its switches own (`setting: bit N has no
  switch` otherwise).
- The word is written whole: read, change, write, with no transaction (spec
  [§4.4](../../spec/4-dmp.md#44-basic-access)), and "one at a time" holds per hub only. While a switch changes the
  word, nothing else may program the receiver: no other tool on the bus, no programming at the receiver itself.
  Another change made between the hub's read and its write is overwritten, bit 8 included, and the read-back still
  matches.

## What is untested

- Role `tool` (a receiver next to a control unit): the hub's key events and remote management on hardware. The Gate
  Console read the remote list and the configuration word in this role.
- A receiver that does not accept a 3.3 V high (the shifter variant above).
- Other receivers than the OXILR.

## Without hardware

[oxilr-host-sim.yaml](../../examples/oxilr-host-sim.yaml) runs all of the above on the ESPHome host platform against
the library's simulator ([bench.md](bench.md)); `tests/e2e/oxilr_host_sim.py` drives it.
