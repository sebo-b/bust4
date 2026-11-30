# 2. Link layer

## 2.1 Break

Every frame MUST be preceded by a break: the line held low, which a receiver reads as a `00` byte. The break is part of the protocol. A frame sent without one is not accepted.

The minimum low time a receiver accepts is `UNKNOWN`. New implementations SHOULD use the first method below.

| Method | Low time | Status |
|---|---|---|
| Byte `00` at 9600 baud | about 0.94 ms | `TESTED` on HO7124 and OXILR |
| Break produced by OXILR | 576–577 µs | `TESTED` (measured) |
| Byte `00` at 19200 baud | 469 µs, shorter than one 8N1 character (521 µs) | Used by some interfaces, not tested |

A receiver sees the break as a `00` byte, often with a framing error, followed by `55`. A receiver MUST NOT require the framing error. A plain UART is sufficient for listening. `TESTED`

## 2.2 Frame format

```
[break] 55 SIZE | TO.adr TO.ept FROM.adr FROM.ept PROTO MSGLEN CRC1 | MSG[0..n-1] CRC2 | SIZE
```

| Field | Size | Meaning |
|---|---|---|
| `55` | 1 | Start code. `F0` starts a [bootloader frame](10-firmware-update.md#102-bootloader-frame) instead |
| `SIZE` | 1 | Byte count from `TO.adr` to `CRC2` inclusive, equal to `n + 8` |
| `TO` | 2 | Destination address and endpoint |
| `FROM` | 2 | Source address and endpoint |
| `PROTO` | 1 | `01` DEP ([chapter 3](3-dep.md)), `08` DMP ([chapter 4](4-dmp.md)) |
| `MSGLEN` | 1 | `n + 1` |
| `CRC1` | 1 | XOR of the six bytes `TO.adr` to `MSGLEN` |
| `MSG` | n | Payload |
| `CRC2` | 1 | XOR of `MSG` |
| `SIZE` | 1 | Copy of the first `SIZE` |

A device accepts a frame addressed to it only if all of the following hold:

- `TO.adr` equals its own address or `FF`.
- `TO.ept`, ignoring bit 7, equals its own endpoint, or `TO.ept & 7F` is `7F`.
- `SIZE` equals `MSGLEN + 7`.
- `CRC1` and `CRC2` match.

These rules describe addressed reception. A tool that listens for events MUST instead accept every frame with valid checksums, whatever its `TO`, because state events may be addressed to other endpoints ([§3.4](3-dep.md#34-state-event)).

The maximum `SIZE` depends on the device, at most 60 to 63. On HO7124 a whole frame is limited to 60 bytes, so `SIZE` MUST NOT exceed 57.

Example, a `WHO` request from a tool at `00 70` to all devices:

```
55 0D FF FF 00 70 08 06 7E 00 04 99 00 00 9D 0D
```

| Bytes | Field |
|---|---|
| `55` | Start code |
| `0D` | `SIZE` = 5 + 8 |
| `FF FF` | To all devices |
| `00 70` | From |
| `08` | DMP |
| `06` | `MSGLEN` |
| next byte | `CRC1` |
| `00 04 99 00 00` | `MSG` |
| next byte | `CRC2` |
| `0D` | `SIZE` copy |

## 2.3 Addressing

An address is two bytes on the wire.

| Byte | Encoding |
|---|---|
| `adr` | Series, or network. `FF` = all series |
| `ept` | Bits 0–6: endpoint. `7F` in those bits = all endpoints. Bit 7: tool flag, ignored when matching |

Programming tools offer series 0–63 and address 1–128 for configuring a device. How address 128 is encoded on the wire is `UNKNOWN`, since the endpoint field holds 7 bits and `7F` is the wildcard. The series range applies to configured devices: interfaces can use a source address outside it, such as `50 90`.

| Address | Usage |
|---|---|
| `00 03` | Control unit, factory default |
| `00 0A` | Receiver in a control unit's SM socket |
| `xx 81` | Programming tool. Tools set bit 7 of their own endpoint |
| `FF FF` | All devices on all series |
| `00 FF` | All devices in series 0 |
| `50 90` | Wi-Fi interface. Endpoint `10` with the tool flag set |
| `FF 01` | Used as a destination by HO7124 state events |

A tool SHOULD pick an endpoint not used by any other device on the bus, and SHOULD set bit 7 of its `FROM.ept`.

## 2.4 Access and timing

| Rule | Value |
|---|---|
| Before transmitting | Wait for a quiet line. If another device is transmitting, defer |
| Spacing between requests | At least 100 ms recommended |
| Typical reply latency | Under 55 ms |
| Reply timeout | 500 ms, with retries |
| Control-unit reply delay | Randomised backoff |

There is no arbitration beyond listening first and checking the echo. A frame that collides is lost, so a sender MUST be prepared to retry a request. It MUST NOT blindly retry a motion command.

A receiver MUST drop frames whose `FROM` is its own address, since it hears its own traffic. On some units the echo comes back corrupted, so an invalid frame during your own transmission is not a fault.
