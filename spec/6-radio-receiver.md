# 6. Radio receiver (device 0A)

Applies to OXI-family receivers in a control unit's SM socket. The OXILR AK01b is the only receiver tested. Newer multi-protocol receivers extend this set.

Receivers answer without any handshake. On a real bus they respond to an address such as `00 0A`.

## 6.1 Identity

| Register | Reply on OXILR |
|---|---|
| `00/04` WHO | `0A` |
| `00/09` | Product string |
| `00/0A` | Hardware version |
| `00/0B` | Firmware version |
| `00/0C` | `Radio 0` |
| `00/0F` | Menu entries for the device information registers |

Status: `TESTED` on OXILR.

## 6.2 Register list

"OXILR" is `TESTED` presence on AK01b. "Listed" means INFO answers status `00`, but GET and SET answer `FD`.

| Reg | Name | OXILR | Description |
|---|---|---|---|
| `00` | Device type | yes | Reads `01` |
| `10` | PIN | yes | [§6.5](#65-pin-keys-and-certificates) |
| `20` | Delete memory | yes | `DANGER` Codes, codes and keys, or everything. See [§6.12](#612-delete-memory-0a20) |
| `25` | Remote memory | yes | [§6.3](#63-remote-memory) |
| `26` | Learn mode | yes | [§6.4](#64-learn-mode) |
| `31` | Certificates | yes | [§6.5](#65-pin-keys-and-certificates) |
| `32` | Altera key | yes | [§6.5](#65-pin-keys-and-certificates) |
| `33` | Distributor key | yes | [§6.5](#65-pin-keys-and-certificates) |
| `34` | Installer key | yes | [§6.5](#65-pin-keys-and-certificates) |
| `35` | Installation key | yes | [§6.5](#65-pin-keys-and-certificates) |
| `40` | Configuration word | yes | [§6.6](#66-configuration-word-0a40) |
| `41` | Radio code configuration | yes | Reads `00`. See [§6.13](#613-radio-code-configuration-0a41) |
| `50` | Send radio code | listed | Not implemented on AK01b. Record format on other receivers `UNKNOWN` |
| `51` | `UNKNOWN` | listed | Not implemented on AK01b. Purpose `UNKNOWN` |

On receivers, `FD` is assumed to mean the same as on control units: register not implemented.

## 6.3 Remote memory

Each slot holds one record. Slots 0–1023 have been read on OXILR. The slot count of other models is `UNKNOWN`.

| Operation | Message | Reply |
|---|---|---|
| Read slot N | `0A 25 99 00 02 <N hi> <N lo>` | `0A 25 01 0A 00 <N hi> <N lo> <8 B>` |
| Write slot N | `0A 25 A9 00 0A <N hi> <N lo> <8 B>` | `0A 25 39 00 00` |

Status: `TESTED` on OXILR. Each slot read takes about 0.3 s. Reading all slots takes several minutes.

Slot `FFFF` as a write target means first free slot. An empty slot reads as `FF` × 8.

### 8-byte record

| Byte | Meaning |
|---|---|
| 0–2 | Remote serial, 24 bit, little-endian |
| 3 | High nibble: key. `0` = Mode I, whole remote. `1`, `2`, `4` = channel 1, 2, 3 in Mode II. Low nibble: 0 |
| 4–5 | Rolling counter, little-endian |
| 6 | High nibble: Mode II command or function code, [§6.7](#67-mode-ii-command-numbers). `0` in Mode I. Low nibble: group |
| 7 | Bits 7–6: priority. Bits 5–4: remote type. Bits 3–0: authorisation group on one-way remotes, battery level × 4 on bidirectional remotes |

The byte 6 low nibble and all of byte 7 read 0 on OXILR.

Example, Mode I record for serial `123456`, counter 331, written to the first free slot:

```
55 17 00 0A 00 70 08 10 62 0A 25 A9 00 0A FF FF 56 34 12 00 4B 01 00 00 B6 17
```

A record takes effect at once. The receiver accepts the counter jumping forward.

Delete a slot by writing `FF` × 8.

### 10-byte record

Newer receivers extend the record to 10 bytes.

| Byte | Meaning |
|---|---|
| 0–7 | As the 8-byte record |
| 8 | Protocol id, [§6.8](#68-radio-protocols) |
| 9 | Model. Values are defined by the receiver and are `UNKNOWN` |

Bytes 8 and 9 both `FF` mean an empty slot.

## 6.4 Learn mode

`SET 0A/26 = 64` starts learn mode and is acknowledged with `29`. A client SHOULD repeat the SET every 10 s while learning. `SET 0A/26 = 00` exits.

An **unstored** remote's press is reported about three times, about 0.7 s apart:

```
0A 26 41 08 00 <key nibble + serial, 4 B> <counter hi> <counter lo> 00 00
```

Example, serial `123456`, channel 2, counter 331:

```
0A 26 41 08 00 20 12 34 56 01 4B 00 00
```

Learn mode only **reports**. It stores nothing. To add the remote, write a record built from the report. A remote already stored produces no report.

Status: `TESTED` on OXILR.

## 6.5 PIN, keys and certificates

| Register | Content | Encoding |
|---|---|---|
| `10` PIN | 32-bit number, maximum 4294967295. `00000000` = unset | Big-endian: 12345 is `00 00 30 39`. Enabling the PIN also clears bit 8 of `40` |
| `31` Certificates | Four entries of 4 bytes, index 0–3. Index 0 is factory-set, 1–3 personal. `FF FF FF FF` = unset | Big-endian. Used to enrol remotes out of radio range. A tool MUST NOT change index 0 |
| `32` | Altera key. `FFFF` = unset. Bits 12–15 set mark an original key, whose value is in bits 0–11 | Reads 2 bytes on AK01b, little-endian. Width on other receivers `UNKNOWN` |
| `33` | Distributor key. `0000` = unset | As `32` |
| `34` | Installer key. `0000` = unset | As `32` |
| `35` | Installation key. `0000` = unset | As `32` |

A changed code MUST also be held by the remotes and tools that use it. Losing a key prevents further programming. A client MUST read a key back after a write.

Reading `31`–`35` is safe, but returns installation credentials. A tool SHOULD NOT decode, log or report their values. Raw frame views show the bytes as received: any device on the bus can read them.

A set PIN blocks the receiver's programming button and programming tools unless the PIN is known, and also disables the button and LED on some receivers. The PIN is readable with a GET. It keeps out tools that respect it, not a party on the bus.

Status: the byte orders of `10` and `32`–`35`, the entries of `31` and the unset values of the keys are not `TESTED` on OXILR.

## 6.6 Configuration word (`0A/40`)

A 16-bit word, **active low**: a cleared bit enables the feature. `FFFF` means everything is off, and is the factory state.

| Bit | Value with only this enabled | Feature |
|---|---|---|
| 0 | `FFFE` | Radio repeater |
| 1 | `FFFD` | Stop exactly on key release |
| 2 | `FFFB` | Repeat received codes on the bus |
| 3 | `FFF7` | Receive codes from the bus |
| 4 | `FFEF` | Authorisation groups |
| 8 | `FEFF` | PIN management |
| 9 | `FDFF` | Block enrolment by old-and-new remote key sequence near the receiver |
| 10 | `FBFF` | Block enrolment by enable code copied from a stored remote |
| 11 | `F7FF` | Block enrolment by a remote pre-loaded with this receiver's certificate |
| 12 | `EFFF` | Disable rolling-code window check |
| 13 | `DFFF` | Only accept remotes with their original factory code |
| 14 | `BFFF` | Disable priority management |

Bits 9–11 are not a memory write-protect. Each one closes one path by which a new remote can enrol itself over the air. None of them restricts pairing at the receiver button, deletion, or tool access.

On AK01b, bit 2 had no effect on what is sent on the bus. `TESTED`

## 6.7 Mode II command numbers

In Mode II a key is stored with a command number from 1 to 15. The receiver sends that number, and the **control unit** maps it to a function using its own list. The numbers are therefore defined by the control unit, not by the receiver.

A receiver driving its own outputs, with no control unit, treats the stored value as a function code:

| Code | Function | | Code | Function |
|---|---|---|---|---|
| 0 | None | | 8 | Toggle output 4 |
| 1 | Activate output 1 | | 9 | Tubular motor 1 |
| 2 | Activate output 2 | | 10 | Tubular motor 2 |
| 3 | Activate output 3 | | 11 | Timer 1 |
| 4 | Activate output 4 | | 12 | Timer 2 |
| 5 | Toggle output 1 | | 13 | Venetian blind 1 |
| 6 | Toggle output 2 | | 14 | Venetian blind 2 |
| 7 | Toggle output 3 | | | |

## 6.8 Radio protocols

| Id | Protocol | | Id | Protocol |
|---|---|---|---|---|
| 1 | Opera O-Code | | 7 | King Gates |
| 2 | FloR | | 8 | V2 |
| 3 | Flo | | 9 | ACM |
| 4 | MHouse | | 10 | Nice ET (old) |
| 5 | SMilo | | 11 | Nice ET (new) |
| 6 | Peccinin | | 12 | BiDi |

## 6.9 Protected operations

Some registers on newer receivers and built-in radios require a challenge-response session. Slot access, PIN, learn mode and keys do not. The exchange is outside the scope of this specification.

## 6.10 Receiver start-up

A receiver not yet bound looks for a control unit by broadcasting `GET 04/00` every 10.5 s:

```
55 0D FF FF 00 0A 08 06 04 04 00 99 00 00 9D 0D
```

The control unit replies with its type. The receiver then broadcasts one frame with the message `04 00 19 01 01`, and stops searching. That message does not fit the [response format](4-dmp.md#42-messages): `01` sits in the status position with no data. It was `01` when the control unit had answered type `03`, so its meaning is `UNKNOWN`. It pauses while keys are active, and any state event resets the 10.5 s timer. A control unit sends nothing further: there is no handshake.

Status: `TESTED` on OXILR.

## 6.11 Status key on bidirectional remotes

The (i) status key on a bidirectional remote puts **no frame on the bus**. The receiver answers the remote from the last state event it heard.

| Last state | Remote shows |
|---|---|
| `04` open | Short green, then 2 s green |
| `07` pause | Short green, then 2 s red |
| `01`, `02`, `03`, `05`, `10`, `11`, `12` | Short red, then 2 s red |
| `00`, `06`, `08`, `09`, `0C`, `0D` | Short red, then 4 short reds with vibration |
| No state event ever received | Timeout |

Status: `TESTED` on OXILR. Bytes after the state in the event are ignored, and movement events (`04 40`) do not change the indication.

## 6.12 Delete memory (`0A/20`)

`DANGER` One byte. A SET selects what is erased:

| Value | Erases |
|---|---|
| `00` | Nothing |
| `01` | Stored remotes |
| `02` | Stored remotes and the keys |
| `FF` | Everything |

Other values are undefined. A tool MUST send only these. `01`, `02` and `FF` cannot be undone: every remote must be enrolled again, and a key that changes MUST also be restored in the remotes and tools that use it.

The erase runs in the background. The reply status does not confirm it, and an error status does not prove that nothing was erased. The erase is complete when slot 0 ([§6.3](#63-remote-memory)) reads empty. A client SHOULD wait about 5 s after `01` and about 7.5 s after `FF` before reading slot 0, then read it until it is empty.

Whether a set PIN blocks this register is `UNKNOWN`.

Status: not `TESTED`. The reply status and the time an erase takes were not observed.

## 6.13 Radio code configuration (`0A/41`)

One byte, active low: a cleared bit selects a coding type.

| Bit | Cleared |
|---|---|
| 4 | Flo |
| 5 | FloR |
| 6 | HCS |
| 7 | The value is defined. Set: undefined |

`FF` means no coding type is configured. More than one type bit may be cleared on a receiver that supports several types. Other bits are `UNKNOWN`. A GET is safe. A SET changes the coding type, and remotes of another coding may stop working.

Status: not `TESTED`. OXILR reads `00`, which does not show that it implements the register.
