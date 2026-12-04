# 8. Status and diagnostics

Some diagnostic bytes carry no information on some products. A descriptor byte of zero means the field is unused. Bytes marked "undefined" MUST be ignored.

## 8.1 Automation status (`04/01`)

| Byte | Meaning |
|---|---|
| 0 | State, [§7.1](7-enumerations.md#71-automation-state) |
| 1 | Flags, below |
| 2 | Last manoeuvre result, [§7.3](7-enumerations.md#73-fault-flash-codes): the most recent `04/DA` entry ([§8.2](#82-manoeuvre-log-04da)), not the live fault |
| 3 | Advanced diagnostic, [§7.4](7-enumerations.md#74-advanced-diagnostic) |
| 4–6 | Modular units: installed, in-error and in-boot module masks |

Example, closed and healthy: `05 FF 00 00`. `TESTED`

Module mask bits: 0 control unit, 1 motor board, 2 radio, 3 Wi-Fi, 4–7 expansion.

Byte 1 differs per product. [§5.1](5-registers.md#recognising-ho7124) shows how to recognise HO7124.

| Bit | HO7124 | Other products |
|---|---|---|
| 0 | `UNKNOWN` | |
| 1 | Positions valid. Clear = positions lost | |
| 2 | Reads 1 | Reads 1 |
| 3 | No search running | |
| 4 | No internal parameter error | |
| 5 | As other products | Clear = battery detected |
| 6 | Reads 1 | Clear = built-in radio |
| 7 | Reads 1 | Clear = modular unit |

Bits 0–4 are `UNKNOWN` on other products.

## 8.2 Manoeuvre log (`04/DA`)

8 bytes. Byte 0 is the most recent entry, byte 7 the oldest. Each entry is a fault code from [§7.3](7-enumerations.md#73-fault-flash-codes), `0` meaning no fault.

When entries are written differs per product:

| Product | Entries |
|---|---|
| HO7124 | One when a fault appears, one when a manoeuvre reaches the end of its travel (normally `0`). Each holds the fault code active at that moment, so a further fault before the next start writes another entry, which may repeat the earlier code. Entries are events, not manoeuvres |
| Firmware `FG01h` | One per manoeuvre, at its end: the fault code that stopped it, or `0`. Codes 2–9 only; a manoeuvre ended by code 1 or 10 logs `0` |

Status: read `TESTED` on HO7124. When entries are written: not `TESTED`.

## 8.3 BlueBus devices (`04/D0`)

27 bytes. Status: `TESTED` on HO7124 for the photocell fields.

Photo slot bits, used wherever "photo bits" appears: 0 Photo, 1 Photo II, 2 Photo 1, 3 Photo 1 II, 4 Photo 2, 5 Photo 3, 6 Photo 2 II.

Edge sensor bits: 0 FTA, 1 FTD, 2 FTB, 3 FTC.

| Byte | Meaning |
|---|---|
| 0 | BlueBus status 1. Bit 3: phototest failed. Other bits `UNKNOWN` |
| 1 | BlueBus status 2. Bit 4: all devices in stand-by. Bit 7: service test failed |
| 2 | Installed photos. Photo bits, bit 7 = group present |
| 3 | Installed edge sensors. Edge bits, bit 7 = present |
| 4 | Installed commands. Bits 0–3 CMD 1–4, 5 Photo open, 6 Photo open II, bit 7 = present |
| 5 | Installed slave. Bit 0 slave motor, bit 7 = present |
| 6 | Photos not working. Photo bits |
| 7 | Edge sensors not working. Edge bits |
| 8 | Commands not working. Bits as byte 4 |
| 9 | Slave not working. Bit 0 |
| 10 | Phototest running. Photo bits |
| 11 | Photo support mask. Photo bits |
| 12 | Bit 7: photos in stand-by. Bits 5, 6 mirror Photo open bits |
| 13, 14 | Zero |
| 15 | Undefined |
| 16 | Slave motor, extra. `UNKNOWN` |
| 17 | Slave motor state, [§7.5](7-enumerations.md#75-bluebus-device-status) |
| 18 | Undefined |
| 19 | **Photo beam clear**. Photo bits, **set = beam clear, clear = interrupted** `TESTED` |
| 20 | Edge sensors, two bits per slot: bits 0–1 FTA, 2–3 FTD, 4–5 FTB, 6–7 FTC. Low bit set = free. Undefined for slots not installed |
| 21 | CMD 1 count as one-hot in bits 0–5. Bits 6, 7: Photo open and Photo open II, set = beam clear (assumed) |
| 22–24 | CMD 2–4 count, one-hot |
| 25, 26 | Undefined |

Radio receivers and programming tools are not reported on this page.

A client MAY reduce the page to one status per device. The first rule that applies gives it:

| Status | When |
|---|---|
| Not present | Its installed bit (bytes 2–5) is clear |
| Stand-by | Byte 1 bit 4 is set, or, for a photo, byte 12 bit 7 |
| Not working | Its bit in bytes 6–9 is set |
| In error | A photo: its phototest bit (byte 10) and byte 0 bit 3 are set |
| On or off | A photo: its bit in byte 19, read only where its bit in byte 11 is set. An edge sensor: its low bit in byte 20. A command: any count bit in bytes 21–24. Photo open: byte 21 bits 6, 7. "On" for a photo or edge sensor means its beam is clear |
| Slave state | The slave motor: byte 17, [§7.5](7-enumerations.md#75-bluebus-device-status) |

Byte 11 is a support mask, not a per-unit value. On HO7124 it reads `7F` unless the photos are masked out, then `00`. A photo whose bit in byte 11 is clear has no beam state.

Status: the reduction is not `TESTED`.

## 8.4 Inputs and outputs (`04/D1`)

A bitmap page, 14 or more bytes. The descriptor shows which bits exist on the unit: **a bit not set in the descriptor is not installed**.

| Byte | Bits |
|---|---|
| 0 | b0 halt (set = OK), b1 input 1, b2 input 2, b3 input 3, b4 loop 1, b5 loop 2 |
| 1 | Buttons 1–3 |
| 2 | b0/b1 open/close limit M1, b2/b3 M2, b4/b5 release M1/M2, b6 direction (set = left), b7 motor (set = M1) |
| 3 | Encoder state and input M1/M2. b0/b1 encoder state, set = fault |
| 4 | Outputs: M1, M2, out 1, 2, 3, fan, green, red |
| 5 | STOP input type: 1 B1, 2 B2 (`UNKNOWN` meaning), 3 NC, 4 NO, 6 8k2 edge. Other values `UNKNOWN` |
| 6 | Radio inputs 1–4 |
| 7, 8 | Bus command inputs, Mode I and II |
| 9 | Thermal, heating, stand-by, battery (b3), mains frequency (b4, set = 60 Hz), automatic opening |
| 10 | Errors: positions, BlueBus, halt, function, regulations, map 1, map 2 |
| 11 | Limiter: 0 OK, 1 and 2 thresholds, 3 motor alarm |
| 12 | b0–b2 output overload, set = overload. Encoder overtravel |
| 13 | `UNKNOWN` |
| 14, 15 | Inputs and outputs 4–6 |

STOP type values `TESTED` for `04` on HO7124.

Product-specific values, which can appear even where the descriptor lists the field:

| Product | Field |
|---|---|
| HO7124 | Bytes 10 and 11 read `00`, which does not indicate an absence of errors |
| RB500HS | Byte 11 reads `02`. Byte 10 uses bit 3 |
| SN6041 | Byte 10 uses bit 3 |
| SO2000, S4BAR | Byte 8 can read `00` while active. Byte 10 uses bits 0, 2 and 5 |
| S4BAR | Byte 12 bits 4–5 and byte 3 bit 0 read 0 |
| MC824H | Byte 11 reads `00`. Byte 6 can hold an earlier value |
| DPRO924 | Byte 11 is not used |
| MC800 | Byte 11 reads `FF` |

## 8.5 Hardware values (`04/D2`)

16-bit big-endian words. Word *n* is at byte offset 2 × *n*.

| Word | Value | Unit |
|---|---|---|
| 0 | Work time | s |
| 1 | Pause time | s |
| 2 | Courtesy light time | s |
| 3 | Mean bus current | scaled |
| 4 | Service voltage | V |
| 5, 6 | Torque M1, M2 | scaled |
| 7 | Temperature | °C |
| 8, 9 | Voltage M1, M2 | scaled |
| 10, 11 | Speed M1, M2 | scaled |
| 12, 13 | `UNKNOWN` | |

"Scaled" values display as *value × 100 / full scale*. Full scale is the low 15 bits of that word's big-endian entry in the descriptor. If the entry's top bit is clear, the word is not installed.

Status: word positions `TESTED` on HO7124 for words 1, 3 and 4.

On HO7124, words 5, 6, 8 and 9 have full scale `0FFF` (4095): the converter's range, not a physical unit. Their percentage is a share of that range. Other products use other full scales for the same words. Not `TESTED`.

On HO7124, work time and temperature read 0. Motor values read near zero at rest. Some families may report the words offset by one word position. A client SHOULD check against a known value such as the pause time.
