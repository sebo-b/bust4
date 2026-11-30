# ESP32 on a control unit's BusT4 header

> Facts come from spec chapter 1 and from one measured build on an HO7124. Anything marked *untested* has
> not been checked on hardware.

> **Safety.** BusT4 can move a gate (spec [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)).
> Keep the gate in view whenever the ESP may send a command, and read §9.1 before transmitting anything.

## What you need

- An ESP32 board and a way to power it (the measured build used a USB power bank).
- A bidirectional level shifter whose high side is open-drain with a 10 kΩ pull-up (BSS138 type).
- A meter, to find VCC and GND on the header before connecting anything.

## The bus at the header

From spec [§1.1](../../spec/1-physical-layer.md#11-logic-level-bus) and [§1.5](../../spec/1-physical-layer.md#15-connecting-a-tool):

- 5 V logic, idle high, UART 19200 8N1, half duplex, wired-OR: any device pulls the line low.
- The control unit provides the idle pull-up (10 kΩ to +5 V).
- Outputs must be open-drain or diode-isolated; a push-pull output fights other transmitters.
- An ESP32 is a 3.3 V part: use a level shifter or a 5 V-tolerant input. A bidirectional level shifter whose high
  side is open-drain with a 10 kΩ pull-up works (spec §1.5, `TESTED`).
- A device that holds the line low while unpowered or booting blocks the whole bus: the design must release the line
  in every power state (spec §1.1).

### Header pinout

Spec [§1.2](../../spec/1-physical-layer.md#12-control-unit-header), `TESTED` on HO7124. Every pin number in this guide
is the spec §1.2 numbering: viewed from the front, with the cut in the enclosure opening at the bottom.

```
  1     3     5     7     9
 GND   UNK   VCC   +5V    TX

  2     4     6     8    10
 n/c   n/c   n/c    RX   GND
       \____ cut ____/
```

- Pin 8 is RX into the control unit: the ESP's TX goes here (through the shifter).
- Pin 9 is TX out of the control unit, carrying the receiver's traffic too: the ESP's RX comes from here.
- **Pin 5 is VCC, unregulated: 31 V measured on HO7124.** Leave it unconnected. Putting it on a logic pin can destroy
  the control unit.
- Other control units may differ. **Meter VCC and GND before connecting anything** (spec §1.2). GND sits at two
  opposite corners, so only VCC shows which way round the header is.
- Never plug a receiver into the header: the receiver socket has another pinout (spec §1.3).

## Wiring

One build, measured on an HO7124: an ESP32 powered from a USB power bank, a BSS138-type bidirectional level shifter.
Its high side is open-drain with a 10 kΩ pull-up, so it shares the control unit's RX line with the receiver.

| ESP32 | Shifter low side | Shifter high side | Header pin (spec §1.2) |
|---|---|---|---|
| 3V3 | LV | | |
| 5V / VIN | | HV | |
| GND | GND | GND | 1 or 10 |
| GPIO4 (TX) | LV1 | HV1 | 8, RX into the control unit |
| GPIO18 (RX) | LV2 | HV2 | 9, TX out of the control unit |
| | | | 5, VCC: **unconnected** |

## YAML

The tool role with separate TX and RX lines; the full example is [gate-basic.yaml](../../examples/gate-basic.yaml),
which uses GPIO21 for TX. With the wiring above:

```yaml
external_components:
  - source: github://sebo-b/bust4@main
    components: [bust4]

bust4:
  tx_pin: GPIO4
  rx_pin: GPIO18
  role: tool          # address 50 90 (spec 2.3)
  # control_unit: 0x0003   # optional; without it the control unit is discovered (spec 4.5)

cover:
  - platform: bust4
    name: Gate
```

The ESP reads what its entities need (command list, status, positions) at start and after a reconnect, then only
listens; if no control unit answered at start, it looks again only when one sends an event. It sends a command only
when an entity is used. `tx_idle_at_boot` (default on with `tx_pin` + `rx_pin`) drives TX high from before setup;
with a shifter whose high side is open-drain that keeps the line released (spec §1.1). Every option and entity:
[reference](../reference/bust4.md).

Moving the ESP to another control unit: restart it afterwards, so it discovers the new unit at start (spec
[§4.5](../../spec/4-dmp.md#45-discovery)) instead of using the menu, descriptors and positions it read from the old
one.

## First test

1. Before installing on the control unit, meter the header (VCC and GND) and the shifter's high side.
2. Install the YAML, then watch the log: the hub logs the control unit it found (`control unit at 0003`, or the
   address it answered from) and the reads of its entities.
3. With someone watching the gate, check the state in Home Assistant against the gate, then try Stop first, then
   open and close.

With the measured wiring a WHO broadcast (spec [§4.5](../../spec/4-dmp.md#45-discovery)) was answered by both the
control unit and the receiver, read on pin 9.

## What is untested

- Whether the ESP hears its own frames on this wiring (spec §1.1).
- Whether a power bank stays on at the ESP's low current.
- Other control units than HO7124: their header may differ.
