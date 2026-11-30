# 10. Firmware update

> `DANGER` **This procedure can brick the device, and we discourage using it.** An interrupted or incompatible update can leave a device unable to start. Programming tools and interfaces use this mechanism to update control units, and it is documented here for completeness.

A device is updated through its bootloader. Its main firmware is replaced. Whether these frames can also rewrite the bootloader itself is `UNKNOWN`.

Newer modular control units use a different update protocol, which this specification does not describe.

## 10.1 Entering the bootloader

A DMP SET of `00/F0`, with no data, reboots the device into its bootloader. It MUST be addressed to the target device:

```
55 0D 00 03 00 70 08 06 7D 00 F0 A9 00 00 59 0D
```

Sent to `FF FF`, it would reboot every device on the bus that implements it. A broadcast is acceptable only when the target is the only device connected.

A tool MUST NOT require a reply. A device already in its bootloader does not answer this request, and that is the normal state when resuming a failed update.

## 10.2 Bootloader frame

Bootloader frames use a different start code and layout from [normal frames](2-link-layer.md#22-frame-format), and are preceded by the same [break](2-link-layer.md#21-break).

```
[break] F0 LEN TO.adr TO.ept FROM.adr FROM.ept DATA[0..n-1] XOR
```

| Field | Size | Meaning |
|---|---|---|
| `F0` | 1 | Start code |
| `LEN` | 1 | `n + 4` |
| `TO` | 2 | Destination address and endpoint |
| `FROM` | 2 | Source address and endpoint |
| `DATA` | n | First byte is the operation, see below |
| `XOR` | 1 | XOR of `LEN` through the last `DATA` byte |

A sender hears the echo of its own frame first, then the reply, which is also preceded by a break.

Example, Identify to all devices from a tool at `00 70`:

```
F0 05 FF FF 00 70 02 77
```

## 10.3 Operations

| Operation | `DATA` | Reply `DATA` |
|---|---|---|
| Identify | `02` | `<status> <hardware string> <2 B UNKNOWN>` |
| Start | `10` | `<status>` |
| Write | `01 <Intel HEX record>` | `<status>` |
| Read checksum | `03` | `<status> <1 B UNKNOWN> <checksum, 3 B>` |
| Commit | `01 00 00 00 01 FF` | `<status>` |

`status` `00` means OK. Other values are `UNKNOWN`.

The checksum is a 24-bit big-endian value returned by the device. A tool compares it with the checksum expected for the image.

The Write record is a binary Intel HEX record: byte count, 16-bit address, record type, data and checksum, without the leading `:` and not as ASCII. Commit is the Intel HEX end-of-file record.

## 10.4 Sequence

1. Send the reboot request in [§10.1](#101-entering-the-bootloader) and ignore any reply.
2. Send Identify. Use `FF FF` only if the target is the only device that can be in its bootloader. Whether a device in its bootloader answers its normal address is `UNKNOWN`, so if unsure, disconnect other devices first. Take the device's address from `FROM` in the reply, and use it for every later frame.
3. Compare the hardware string with the hardware the image is built for. A tool MUST stop if they do not match.
4. Send Start.
5. Send each Intel HEX record as a Write, in file order, stopping before the end-of-file record. Check each status, and wait about 10 ms between records.
6. Send Read checksum, and compare the result with the checksum expected for the image. A tool MUST NOT commit if they differ.
7. Send Commit. The device restarts into the new firmware.

A reply timeout of about 2.5 s is suitable for these frames.

Example, Commit to a device at `00 03`:

```
F0 0A 00 03 00 70 01 00 00 00 01 FF 86
```

