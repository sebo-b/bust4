# 4. DMP: register access

DMP (`PROTO 08`) reads and writes registers. A register is addressed by a device byte and a register byte, written `04/80`.

## 4.1 Devices

| Device | Meaning |
|---|---|
| `00` | Standard, implemented by every device |
| `04` | Control unit |
| `0A` | Radio receiver |
| `11` | Power supply |
| `01` | Programming tool |
| `06` | Screen |

## 4.2 Messages

Request:

```
<device> <register> <op> <offset> <length> [data...]
```

Response:

```
<device> <register> <run> <end> <status> [data...]
```

`op` and `run` are built from flag bits:

| Bit | Meaning |
|---|---|
| `80` | Request |
| `40` | Event |
| `20` | Set |
| `10` | Get |
| `08` | Acknowledge |
| `01` | Final |

| Value | Meaning |
|---|---|
| `99` | GET request |
| `A9` | SET request |
| `89` | INFO request (descriptor or capability) |
| `19` | GET done |
| `18` | GET, more pages follow |
| `29` | SET done |
| `39` | SET done, on receivers |
| `09` | INFO reply |
| `01` | Receiver memory read reply |
| `41` | Unsolicited event |

`offset` is the start of a paged read. `end` is the offset after this chunk, that is `offset` plus the data length. For a single reply from offset 0 it equals the data length.

MC800 firmware `CHA00b` answers GET `04/2B` and `04/8D` with `end` one higher than its data: `04 8D 19 02 00 32` carries one data byte, `32`, which is the whole value. A client MUST take the data length from the frame, not from `end`. A client that compares `end` with the data length to reject late replies MAY accept a single final reply whose data length is the register's descriptor size. `TESTED` on `CHA00b`.

## 4.3 Status codes

| Status | Meaning |
|---|---|
| `00` | OK |
| `F0` | INFO not implemented for a register that exists |
| `F1` | GET not implemented, or index out of range |
| `F2` | SET not implemented, or index out of range |
| `FC` | Malformed operation (bit 3 missing) |
| `FD` | Register not present |
| `FE` | Device not present |

`F2` does not always mean nothing happened. Some units act on a SET and then answer `F2`. A client MUST read back after a refused write.

## 4.4 Basic access

Values are big-endian unless stated otherwise. SET takes effect immediately, and there is no transaction. Persistence to non-volatile memory is delayed by an unspecified time.

| Purpose | Frame |
|---|---|
| WHO to all | `55 0D FF FF 00 70 08 06 7E 00 04 99 00 00 9D 0D` |
| Reply, control unit | `55 0E 00 70 00 03 08 07 7C 00 04 19 01 00 04 18 0E` |
| Reply, receiver | `55 0E 00 70 00 0A 08 07 75 00 04 19 01 00 0A 16 0E` |
| GET status | `55 0D 00 03 00 70 08 06 7D 04 01 99 00 00 9C 0D` |
| Reply, closed | `55 11 00 70 00 03 08 0A 71 04 01 19 04 00 05 FF 00 00 E2 11` |
| SET auto-close on | `55 0E 00 03 00 70 08 07 7C 04 80 A9 00 01 01 2D 0E` |
| Reply | `55 0D 00 70 00 03 08 06 7D 04 80 29 00 00 AD 0D` |
| Not supported | `55 0D 00 70 00 03 08 06 7D 00 00 19 00 FD E4 0D` |

### Indexed registers

Registers flagged as arrays hold one value per index, normally per motor (`0` = motor 1, `1` = motor 2). `TESTED` on `04/24`.

| | Message |
|---|---|
| GET | `04 <reg> 99 00 03 <idx> 00 00` → reply data `<idx> <value>` |
| SET | `04 <reg> A9 00 <1+size> <idx> <value>` → `29`, no data |

Out-of-range indexes return `F1` (GET) or `F2` (SET).

Indexes are zero-based. The two trailing `00` bytes of the GET are part of the observed request form.

> `DANGER` A control unit may accept out-of-range indexed 1-byte values. A client MUST validate against the descriptor before SET, where the register has one.

Example, on current HO7124 firmware, set the opening deceleration of motor 1 to 20 %:

```
55 0F 00 03 00 70 08 08 73 04 24 A9 00 02 00 14 9F 0F
```

## 4.5 Discovery

There is no start-up handshake, and devices are peers. A client discovers a control unit like this:

1. GET `04/00` to `FF FF` returns the control unit's address and automation type. Some control units let the receiver answer a broadcast first, so a client MUST NOT assume the first reply is the control unit. WHO (`00/04`) identifies the type.
2. INFO `04/08` lists supported DEP commands. Reply data: `01 00 F2 61 <count> <commands...>`.
3. GET `00/10` reads the menu.
4. INFO `04/<reg>` reads each item's descriptor.

Where a register has a descriptor, a client MUST use it for size, range, unit and list values. **Formats differ per product**, see [Appendix A](appendix-a-family-formats.md).

Some registers have no descriptor. These include all of device `00`, `04/00`, `04/01`, `04/DA`, and radio receiver registers. Their format is given in this specification, and they are shown as `no descriptor` in Appendix A. A control unit answers INFO on them with status `F0` and no data. MC800 firmware `CHA00b` answers INFO on `04/DE` with `F2` instead, and its GET works. `TESTED` on `CHA00b`.

### Descriptor format

| Byte | Meaning |
|---|---|
| 0 | Bits 0–6: value size in bytes. Bit 7: `UNKNOWN`, not seen set |
| 1 | Function type, table below |
| 2 | Format or unit, table below |
| 3 | Flags, table below |
| next | If flag `80`: index count, `flags & 3` bytes wide, big-endian. Otherwise `flags & 0F` is the block size |
| then, for a list | Count, then count × size bytes. For unit `08`: all remaining bytes are NUL-terminated strings |
| then, for a range | Minimum, maximum, step, each of value size, big-endian, then a 2-byte scale if bytes remain |

Omitting the index-count byte misreads ranges. `01 00 0B 81 02 00 32 01` is 1 byte, type `00`, unit `0B`, flags `81` (array, index count 1 byte wide), index count `02`, then range `00`–`32`, step `01`: two indexes, range 0–50, not 2–50.

| Function type | Meaning | | Function type | Meaning |
|---|---|---|---|---|
| `00` | Standard | | `30` | Memory code |
| `03` | Text | | `38` | Events |
| `05` | Date | | `39` | Command |
| `06` | Time | | `3A` | GSM |
| `0E` | PIN | | `80` | Execute (trigger) |
| `0F` | Password | | `81` | Diagnostic |
| `24` | Position | | `82` | Clear |
| `25` | Virtual position | | | |
| `26` | Automatic position | | | |

| Unit | Meaning | | Unit | Meaning |
|---|---|---|---|---|
| `00` | None | | `17` | Degrees |
| `01` | On/off | | `18` | N |
| `02` | Bits | | `19` | A |
| `03` | Hex | | `1A` | mA |
| `04` | Unsigned integer | | `1B` | V |
| `05` | Signed integer | | `1C` | mV |
| `06` | Character | | `1D` | W |
| `07` | String | | `1E` | mW |
| `08` | String list | | `30` | Radio code |
| `0A` | % | | `E0`–`E3` | Diagnostic pages |
| `0B` | % value | | `F0` | Device list |
| `10` | Minutes | | `F2` | Device command list |
| `11` | Seconds | | `F3` | Command mode list |
| `12` | Milliseconds | | `F4` | Output list |
| `13` | Pulses | | `F5` | Function mode list |
| `14` | m | | `F6` | Input list |
| `15` | cm | | `F7` | Delete list |
| | | | `F8` | PSU type list |
| | | | `F9` | PSU charge list |
| | | | `FB` | Out-of-service list |

| Flag | Meaning |
|---|---|
| `80` | Array, one value per index |
| `40` | List |
| `20`, in a list | Key: the wire value is the list item itself |
| `20` clear, in a list | **Index: the wire value is the position in the list** |
| `20`, in a range | Multiply by scale |
| `10`, in a range | Divide by scale |

Function type `25`: the raw value is displayed divided by `04/10`, and written raw.

Example: `01 00 0A 01 00 64 05` on `04/34` is 1 byte, %, range 0–100, step 5.

## 4.6 Menu tree

GET `00/10` returns a device's menu, paged. The data byte is the profile of the device asked: `04` for a control unit, `11` for a power supply. Paging is the same for both. Each entry is two bytes: `<flags> <register>`. The power supply form is not `TESTED`.

| Flag bits | Meaning |
|---|---|
| 0–2 | Indent |
| `08` | Group |
| `10` | Installer can read |
| `20` | Installer can set |
| `40` | User can read |
| `80` | User can set |

The bits are independent. `20` means offered for editing, not writable. Some registers carry the flag and do not accept a SET. The bit meanings are not `TESTED`.

Receivers have no `00/10` menu. OXILR answers `FD` for this register, and offers `00/0F` instead. Other devices are not asked for `00/10`.
