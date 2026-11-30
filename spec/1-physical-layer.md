# 1. Physical layer

BusT4 exists in two electrical forms that carry the same frames.

| Form | Where | Signalling |
|---|---|---|
| Logic level | Control-unit header, receiver (SM) socket | 5 V UART, single shared line, idle high |
| Differential | Cable between devices | Differential pair plus supply on a 4-wire cable |

## 1.1 Logic-level bus

| Parameter | Value | Status |
|---|---|---|
| Logic levels | 0 V / 5 V, idle high | `TESTED` |
| Line coding | UART, 19200 baud, 8 data bits, no parity, 1 stop bit | `TESTED` |
| Direction | Half duplex | `TESTED` |
| Topology | Wired-OR, active low: any device can pull the line low | `TESTED` |
| Idle pull-up | 10 kΩ to +5 V, provided by the control unit | |

### TX and RX are one line

Logically the bus is a **single wire**. The control unit joins receiver TX onto its own line, so every device sees every frame, including its own.

- A transmitter MUST hear its own frame. A device that does not receive its echo treats the frame as collided and abandons it. `TESTED` on OXILR: with no echo, it sends a break about every 105 ms and never a byte.
- Outputs MUST be open-drain or diode-isolated, so a device can only pull the line low. A push-pull output fights other transmitters.
- A device connected without a control unit needs TX and RX joined and a 10 kΩ pull-up to +5 V. `TESTED` on OXILR.
- A device that holds the line low while unpowered or booting blocks the whole bus. A design MUST guarantee a released line in every power state.

Diode-OR with silicon diodes, giving a low level of about 0.6 V, decodes correctly. `TESTED`

## 1.2 Control-unit header

10-pin socket, two rows of five. Layout on HO7124, viewed from the front with the cut in the enclosure opening at the bottom. Pin numbers are those used by this specification.

```
  1     3     5     7     9
 GND   UNK   VCC   +5V    TX

  2     4     6     8    10
 n/c   n/c   n/c    RX   GND
       \____ cut ____/
```

| Pin | Signal | Notes |
|---|---|---|
| 1, 10 | GND | |
| 8 | RX | Into the control unit. Adapter TX connects here |
| 9 | TX | Out of the control unit. Adapter RX connects here. Also carries receiver traffic |
| 7 | +5 V | |
| 5 | VCC | `DANGER` Unregulated, 24–35 V depending on the unit, 31 V measured on HO7124 |
| 2, 4, 6 | n/c | Not connected on HO7124, not part of the bus |
| 3 | `UNKNOWN` | |

The layout is `TESTED` on HO7124. Other control units may differ. Because GND is at two opposite corners, it does not show which way round the header is. VCC does.

> `DANGER` **Measure VCC and GND with a meter before connecting anything to an unfamiliar unit.** Putting the bus supply on a logic pin can destroy the control unit. Do not power an adapter from VCC unless it is designed for that voltage.

## 1.3 Receiver (SM) socket

Two rows of five, viewed from the solder side of the receiver, with the antenna end on the left:

```
  1     3     5     7     9
 ANT   out   out   +5V    TX

  2     4     6     8    10
 ANT   out   out    RX   GND
```

| Pin | Signal | Notes |
|---|---|---|
| 7 | +5 V | |
| 8 | RX | Into the receiver. Pulled to +5 V through 10 kΩ by the control unit |
| 9 | TX | Out of the receiver. Diode-ORed onto the control unit's bus |
| 10 | GND | |
| 1, 2 | ANT | Antenna, not part of the bus |
| 3–6 | out | Channel outputs, not part of the bus. OXILR has three channels, so pin 3 stays idle |

Status: `TESTED` on OXILR.

Pins 7 to 10 have the same numbers on the header and the socket, but header signals are named from the control unit and socket signals from the receiver. A tool wired for the socket has TX and RX the wrong way round on the header.

> `DANGER` **The two connectors are not interchangeable.** Pin 5 is VCC on the header and a channel output on the socket. Never plug a receiver into the header.

## 1.4 Differential cable

| RJ pin (6P4C) | Signal |
|---|---|
| 2 | VCC |
| 3 | Data + (CAN-H type) |
| 4 | Data − (CAN-L type) |
| 5 | GND |

The electrical layer is a CAN-style transceiver used as a plain differential driver. The frames are BusT4 frames, not CAN frames. A cable run may reach 700 m of shielded Cat 5, and tees are allowed. Some interfaces have selectable termination. A programming tool draws about 20 mA or less from the bus.

Some control units need a separate adapter between the header and this cable.

## 1.5 Connecting a tool

Recommended minimum for a tool on the logic-level header:

- A 5 V-tolerant UART, or a level shifter.
- An open-drain driver, or a Schottky diode in series with TX, cathode towards the tool, so the tool can only pull the line low.
- RX connected to the control unit's TX pin, GND from the header.
- VCC left unconnected unless the design is rated for it.

A bidirectional level shifter whose high side is open-drain with a 10 kΩ pull-up works. `TESTED`

## 1.6 Bus power

A control unit may remove power from the bus in stand-by. See [§9.4](9-behaviour-notes.md#94-power-and-stand-by).
