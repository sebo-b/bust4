# 7. Enumerations

Values are decimal unless written as hex in backticks.

## 7.1 Automation state

Used in `04/01` byte 0 and state events.

| Value | State | | Value | State |
|---|---|---|---|---|
| 1 | Stopped | | 10 | Device search finished |
| 2 | Opening | | 11 | Position search finished |
| 3 | Closing | | 12 | Device search failed |
| 4 | Open | | 13 | Position search failed |
| 5 | Closed | | 16 | Stopped in partial 1 |
| 6 | Pre-flashing | | 17 | Stopped in partial 2 |
| 7 | Paused before automatic close | | 18 | Stopped in partial 3 |
| 8 | Searching devices | | 112–120 | Master/slave states (detail `UNKNOWN`) |
| 9 | Searching positions | | | |

| Value | Event | Category |
|---|---|---|
| 129 / 130 | Opened / closed by photocell | Input event |
| 131 / 132 | Opened / closed by command | Input event |
| 133 | Automatic closure | Input event |
| 134 / 135 | Stop / halt by input | Input event |
| 136 | Stop by command | Input event |
| 145 | Force limit | Error |
| 146 | Photocell test | Error |
| 147 | Halt | Error |
| 148 | Configuration memory | Error |
| 149 | Hardware | Error |
| 150 | Double command | Warning |
| 151 | Automation blocked | Warning |
| 152 | Low battery | Warning |
| 153 | Manoeuvre count | Warning |
| 154 | Wear | Warning |
| 155 / 156 | Running on battery / on mains | Warning |
| 157 | Realignment | Warning |
| 158 | Burglary | Warning |
| 159 | Reset | Warning |
| 160 | Safety-class reset | Error |
| 161 | Leaf moved by hand | Warning |
| 162 | Testing | Warning |
| 163 | Board replacement | Error |
| 164 | Motor extra run | Warning |
| 165 | Entering stand-by | Warning |

## 7.2 Cause

Second data byte of a state event.

| Value | Cause | | Value | Cause |
|---|---|---|---|---|
| 0 | None | | 25 | A bus command |
| 1 | Radio | | 26–29 | Bus command 1–4 |
| 2–5 | BlueBus key 1–4 | | 30, 31 | Loop 1, 2 |
| 6 | Sensitive edge | | 32 | Input 4 |
| 7–9 | Input 1–3 | | 33, 34 | Test box button 1, 2 |
| 10–16 | Photo, Photo II, Photo 1, Photo 1 II, Photo 2, Photo 2 II, Photo 3 | | 35, 36 | Input 5, 6 |
| 17, 18 | Photo open, Photo open II | | 37, 38 | Limit switch, NO, NC |
| 19–21 | Edge sensor A, B, C | | 101–105 | Radio command 1–5 |
| 22–24 | Edge sensor A, B, C, with halt | | | |

Cause 25 means "a bus command was accepted". It does not identify which device sent it, and a radio event arriving during a command's validity period can also report 25.

## 7.3 Fault (flash) codes

Used in the event `flash` byte, `04/01` byte 2 and the log `04/DA`. Each code is also the number of lamp flashes.

| Code | Meaning | Note |
|---|---|---|
| 0 | No fault | |
| 1 | BlueBus error | |
| 2 | Photocell intervention | |
| 3 | Obstacle, force limiter | |
| 4 | STOP input | |
| 5 | Internal parameter error | |
| 6 | Maximum manoeuvres per hour | |
| 7 | Electric anomaly | |
| 8 | Blocking command already present | |
| 9 | Automation blocked | |
| 10 | Obstacle by encoder | |
| 11 | Motor fault | HO7124 |

Force-limiter, STOP, photocell and motor-fault codes are reset when the next manoeuvre starts.

## 7.4 Advanced diagnostic

Used in `04/01` byte 3.

| Code | Meaning | Code | Meaning |
|---|---|---|---|
| 0 | None | 29 | BlueBus device search failed |
| 1 | Logic board not provisioned | 30 | BlueBus scan failed at start-up |
| 2 | Logic/motor board mismatch | 31 | Halt input safety test failed |
| 3 | Product or hardware code missing | 32 | Obstacle, force map |
| 4 | Hardware version not supported | 33 | Safety fault during sectional position search |
| 5 | Hardware error on slave | 34 | Safety fault during manoeuvre |
| 6 | Both limit switches active | 35 | Motor low input voltage |
| 7 | Short circuit on BlueBus input | 36 | Work-time timeout |
| 8 | Position programming error, sectional | 37 | Floor not found, sectional |
| 9 | I/O expansion mismatch | 38 | Motor address mismatch |
| 10 | Anti-burglary activated | 39 | I/O expansion mismatch at start-up |
| 11 | Release input on sliding gate | 40 | Motor board provisioning inconsistent |
| 12 | Obstacle, current | 41 | Motor board not responding |
| 13 | Obstacle, encoder | 42 | Radio board not responding |
| 14 | Safety fault during sliding position search | 43 | Motor board scan failed |
| 15 | Release input during position search | 44 | Motor command set mismatch |
| 16 | Inconsistent manoeuvre times | 45 | Motor hardware kit incorrect |
| 17 | Open photo active before manoeuvre | 46 | Parameter transfer to motor failed |
| 18 | Open photo (coast) active before manoeuvre | 47 | Motor overcurrent |
| 19–22 | Open phototest failure | 48 | Motor disconnected |
| 23 | Close photo active before manoeuvre | 49 | Radio command set mismatch |
| 24 | Close photo (coast) active before manoeuvre | 50 | Integrated radio not answering at start-up |
| 25–28 | Close phototest failure | 51 | Integrated Wi-Fi not answering at start-up |
| | | 52 | Product table mismatch on modules |
| | | 53 | Module configuration complete (not a fault) |
| | | 54 | Firmware upgrade incomplete |
| | | 55 | Module replaced with a non-spare part |
| | | 56 | All modules replaced with spare parts |
| | | 57 | Motor over temperature |

Obstruction codes are 12, 13, 17, 18, 23, 24 and 32, together with fault codes 3 and 10.

## 7.5 BlueBus device status

Slave motor state in `04/D0` byte 17, bits 0–2: 0 stopped, 1 opening, 2 closing, 3 open, 4 closed, 5 halt, 6 overcurrent, 7 anomaly.

## 7.6 Function modes

Used by `04/86`, `8A`, `8E`, `B0` and others.

| Value | Mode | | Value | Mode |
|---|---|---|---|---|
| 0 | Off | | 48 (`30`) | Stand-by BlueBus |
| 1 | On | | 49 (`31`) | Stand-by safety |
| 4 | Manual | | 50 (`32`) | Stand-by all |
| 5 | Automatic | | 51 (`33`) | Stand-by automatic |
| 6 | Semi-automatic 1 | | 52 (`34`) | Stand-by automatic 2 |
| 7 | Semi-automatic 2 | | 53 (`35`) | Photo test |
| 8 | Manoeuvre | | 54 (`36`) | Light |
| 16 (`10`) | Open fully | | 55 (`37`) | Heavy |
| 17 (`11`) | Open until photo clears | | 56 (`38`) | Stand-by, internal Wi-Fi on |
| 18 (`12`) | Stop | | 64 (`40`) | All |
| 19 (`13`) | Open fully 2 | | 65 (`41`) | Loop |
| 32 (`20`) | Close | | 66 (`42`) | Photo |
| 33 (`21`) | Save closure | | 67 (`43`) | Command |
| | | | 68 (`44`) | Stand-by, encoder and 13 V on |

## 7.7 Command modes

Used by `04/61`–`6F`, `78`, `79`. Each family offers a subset, listed in its descriptor.

| Value | Mode | | Value | Mode |
|---|---|---|---|---|
| 0 | Not configured | | 16 (`10`) | Apartment block 2 close |
| 1 | Open-Stop-Close-Stop | | 17 (`11`) | Close 2 |
| 2 | Open-Stop-Close-Open | | 18 (`12`) | Hold-to-run close |
| 3 | Open-Close-Open-Close | | 19 (`13`) | Stop and inversion |
| 4 | Apartment block 1 step-by-step | | 20 (`14`) | Temporary stop |
| 5 | Apartment block 2 step-by-step | | 21 (`15`) | Stop |
| 6 | Step-by-step 2 | | 22 (`16`) | Stop and brief inversion |
| 7 | Hold-to-run | | 23 (`17`) | Halt |
| 8 | Industrial | | 24 (`18`) | Halt and brief inversion |
| 9 | Open-Stop-Open | | 25 (`19`) | Halt and inversion |
| 10 (`0A`) | Apartment block 1 open | | 26 (`1A`) | Operation during closing and opening |
| 11 (`0B`) | Apartment block 2 open | | 27 (`1B`) | Operation during closing |
| 12 (`0C`) | Open 2 | | 28 (`1C`) | Stop and inversion towards closure |
| 13 (`0D`) | Hold-to-run open | | 29 (`1D`) | Apartment block locking |
| 14 (`0E`) | Close-Stop-Close | | | |
| 15 (`0F`) | Apartment block 1 close | | | |

## 7.8 Output functions

Used by `04/50`–`56`.

| Value | Function | | Value | Function |
|---|---|---|---|---|
| 0 | None | | 19 (`13`) | Lamp 1 |
| 1 | Gate-open indicator (SCA) | | 20 (`14`) | SCA 1 |
| 2 | Gate open | | 21 (`15`) | SCA 2 |
| 3 | Gate closed | | 22 (`16`) | Always on |
| 4 | Maintenance light | | 23 (`17`) | Lamp 24 V |
| 5 | Flashing light | | 24 (`18`) | Loop output 1 |
| 6 | Courtesy light | | 25 (`19`) | Loop output 2 |
| 7 | Electric lock 1 | | 26 (`1A`) | One-way light, input |
| 8 | Electric lock 2 | | 27 (`1B`) | One-way light, flashing |
| 9 | Electric bolt 1 | | 28 (`1C`) | Alternating light |
| 10 (`0A`) | Electric bolt 2 | | 29 (`1D`) | Buzzer |
| 11 (`0B`) | Suction cup 1 | | 30 (`1E`) | Door state |
| 12 (`0C`) | Suction cup 2 | | 31 (`1F`) | Control unit state |
| 13 (`0D`) | Red light | | 32 (`20`) | Fan |
| 14 (`0E`) | Green light | | 33 (`21`) | One-way light, pedestrian |
| 15 (`0F`) | Radio channel 1 | | 34 (`22`) | Two-door interlock |
| 16 (`10`) | Radio channel 2 | | 35 (`23`) | Active while photocells are obstructed |
| 17 (`11`) | Radio channel 3 | | 36 (`24`) | Off during stand-by |
| 18 (`12`) | Radio channel 4 | | 37 (`25`) | Photo test |

Gate open and Gate closed are energised while the gate is in that state.

## 7.9 Manoeuvre end reason

`04/01` byte 2 and each `04/DA` entry use the codes in [§7.3](#73-fault-flash-codes).
