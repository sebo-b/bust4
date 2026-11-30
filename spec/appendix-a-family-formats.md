# Appendix A: register formats per product

**Do not hard-code these values.** A tool MUST read the descriptor from the unit. This table shows how far products differ, and helps when a unit is not to hand.

The reference set is ten control-unit profiles covering nine products. Each column describes one product, and `HO7124 (older firmware)` an earlier generation of that unit.

Cell format: `size [type] [xN] range/step [scale] unit`.

| Notation | Meaning |
|---|---|
| `RO` | Read only (not stated for `HO7124 (older firmware)`) |
| `xN` | Array of N values |
| `pos`, `vpos` | Position or virtual position |
| `%v` | Percent value |
| `÷N` | Displayed value is the raw value divided by N |
| `÷04/10` | Displayed value is the raw value divided by that register |
| `idx:` | List, and the wire value is the position in the list |
| `exec` | Trigger |
| `clear` | Clear trigger |
| `—` | Not implemented |

| Reg | HO7124 | HO7124 (older firmware) | MC800 | MC824H | RB500HS | SO2000 | S4BAR | WIDES | SN6041 | DPRO924 |
|---|---|---|---|---|---|---|---|---|---|---|
| 00/01 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/02 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/03 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/04 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 00/07 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/08 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 00/09 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 00/0A | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | RO no descriptor |
| 00/0B | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 00/0C | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/10 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 00/12 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/13 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/14 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 00/20 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | — | — |
| 00/23 | RO no descriptor | — | — | RO no descriptor | — | RO no descriptor | — | — | — | — |
| 00/24 | RO no descriptor | — | — | RO no descriptor | — | RO no descriptor | — | — | — | — |
| 00/F0 | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor | no descriptor |
| 04/00 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 04/01 | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | no descriptor | RO no descriptor | RO no descriptor |
| 04/03 | RO 8B text | RO 8B text | — | — | 9B text x3 | 8B text | 8B text | 8B text | 8B text | 8B text |
| 04/05 | — | — | — | — | — | — | — | — | — | 1B exec |
| 04/06 | — | — | — | — | — | — | — | — | — | 1B fnlist 04,06 |
| 04/08 | RO 1B cmdlist 01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,19,1A | RO 1B cmdlist 01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,19,1A | RO 1B cmdlist 01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,19,1A,1B,1C | RO 1B cmdlist 01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,19,1A,1B,1C | RO 1B cmdlist 01,02,03,04,05,06,07,0C,0D,19,0E,1A,0F,10,11,12,0B,13,14,15,16,17,18,1B,1C | RO 1B cmdlist 01,02,03,04,05,06,07,0B,0C,0D,0E,19,1A,0F,10,11,12,1B,1C | RO 1B cmdlist 01,02,03,04,05,0B,0C,0D,0E,19,1A,0F,10,11,12,1B,1C | 1B cmdlist 03,04,02,01 | RO 1B cmdlist 01,02,03,04,05,0B,0C,0D,0E,0F,10,19,1A,11,12 | RO 1B cmdlist 01,02,03,04,05,06,07,0B,0C,0D,0E,0F,10,11,12,19,1A |
| 04/0A | 1B exec | 1B exec | 1B exec | 1B exec | 1B exec | 1B exec | 1B exec | — | 1B exec | — |
| 04/0B | 1B exec | 1B exec | 1B exec | 1B exec | 1B exec | — | 1B exec | 1B exec | 1B exec | — |
| 04/0C | 1B clear dellist 00,01,02,03,7D | 1B clear dellist 00,01,02,03,7D | 1B clear dellist 00,02,01,03,7D | 1B clear dellist 00,01,02,03,7D | 1B clear dellist 00,01,02,03,7D | 1B clear dellist 00,02,01,03,04,05,06,7D | 1B clear dellist 00,02,01,03,04,7D | 1B clear dellist 00,7D | 1B clear dellist 00,02,01,03,04,7D | 1B clear dellist 7D |
| 04/0D | — | — | 1B text strings(2) | RO 10B text | — | — | — | — | — | — |
| 04/0F | — | — | — | no descriptor | no descriptor | no descriptor | no descriptor | — | no descriptor | — |
| 04/10 | RO 2B 0..65535 | 2B 0..65535 | RO 2B x2 0..65535/100 pulse | RO 2B vpos 0..65535 % | RO 2B vpos 0..65535/24 m | RO 2B vpos 0..4095 % | — | 2B 0..65535 | RO 2B vpos 0..65535/5÷04/10 m | RO 2B pos 0..8191 |
| 04/11 | RO 2B x2 0..1000 pulse | 2B x2 0..1000 pulse | RO 2B x2 0..65535/100 pulse | RO 2B pos x2 0..65535 pulse | RO 2B vpos 0..65535/24 m | RO 2B vpos 0..4095 % | RO 1B 0..90 deg | 2B 0..65535 | RO 2B vpos 0..65535/5÷04/10 m | RO 2B 0..65535 |
| 04/12 | 2B x2 0..1000 pulse | 2B pos x2 0..65535 pulse | RO 2B x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | RO 2B vpos 0..65535/24 m | RO 2B pos 0..4095 % | RO 1B 0..90 deg | 2B 0..65535 | RO 2B vpos 0..65535/5÷04/10 m | RO 2B pos 0..8191 |
| 04/13 | 2B x2 0..1000 pulse | 2B pos x2 0..65535 pulse | RO 2B x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | RO 2B vpos 0..65535/24 m | RO 2B pos 0..4095 % | RO 1B 0..90 deg | 2B 0..65535 | RO 2B vpos 0..65535/5÷04/10 m | RO 2B pos 0..8191 |
| 04/16 | — | — | — | 1B oos 00,04 | — | — | — | — | — | — |
| 04/17 | — | — | — | 2B time 30..65535 s | — | — | — | — | — | — |
| 04/18 | — | — | 2B pos x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | RO 2B vpos 0..65535/24 m | 2B pos 0..4095 % | — | — | RO 2B vpos 0..65535/5÷04/10 m | no descriptor |
| 04/19 | — | — | — | — | RO 2B vpos 0..65535/24 m | 2B pos 0..4095 % | — | — | — | no descriptor |
| 04/1B | 1B x2 0..100 %v | 2B x2 0..1000 pulse | 2B pos x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | — | — | — | — | — | — |
| 04/1C | 1B x2 0..100 %v | 2B x2 0..1000 pulse | 2B pos x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | — | — | — | — | — | — |
| 04/1D | 1B x2 0..100 %v | 2B x2 0..1000 pulse | 2B pos x2 0..65535/100 pulse | 2B pos x2 0..65535 pulse | — | — | — | — | — | — |
| 04/20 | — | — | — | — | — | — | — | — | — | 2B 0..0/5 |
| 04/21 | — | — | — | — | 2B vpos 0..65535/24 m | 2B pos 0..4095 % | 1B 0..90 deg | — | 2B vpos 0..65535/5÷04/10 m | — |
| 04/22 | — | — | — | — | 2B vpos 0..65535/24 m | 2B pos 0..4095 % | — | — | — | 2B 0..0/5 |
| 04/23 | — | — | — | — | 2B vpos 0..65535/24 m | 2B pos 0..4095 % | — | — | — | 2B 0..0/5 |
| 04/24 | 1B x2 0..50 %v | 2B x2 0..1000 pulse | 2B x2 0..65535/100 pulse | 2B x2 0..65535/10 pulse | 2B vpos 0..65535/24 m | 2B pos 0..4095 % | 1B 0..90 deg | — | 2B vpos 0..65535/5÷04/10 m | 2B 0..32767/5 |
| 04/25 | 1B x2 0..50 %v | 2B x2 0..1000 pulse | 2B x2 0..65535/100 pulse | 2B x2 0..65535/10 pulse | 2B vpos 0..65535/24 m | 2B pos 0..4095 % | 1B 0..90 deg | — | 2B vpos 0..65535/5÷04/10 m | 2B 0..32767/5 |
| 04/28 | 1B 0..255 pulse | 2B 0..65535 pulse | 1B 0..100 % | 2B 0..65535 pulse | — | — | — | — | — | — |
| 04/29 | 1B 0..255 pulse | 2B 0..65535 pulse | 1B 0..100 % | 2B 0..65535 pulse | — | — | — | — | — | — |
| 04/2A | 2B x2 0..1600/10 ms | 2B x2 0..1600/10 ms | — | 2B x2 0..990/33 ms | — | — | — | 1B 0..200 ms | 1B 0..50 | — |
| 04/2B | 2B x2 0..1600/10 ms | 2B x2 0..1600/10 ms | 1B 0..100/3÷100 s | 2B x2 0..990/33 ms | — | — | — | 1B 0..200 ms | 1B 0..50 | 2B 0..50 pulse |
| 04/30 | — | — | — | — | — | 1B on/off | — | — | — | — |
| 04/31 | 1B 1..50÷10 s | 1B 1..50÷10 s | 1B 0..25÷10 s | 2B 0..2508/33 ms | — | 2B 45..360/5 deg | 1B 5..30 deg | 1B 0..200 ms | 1B 1..50÷10 s | 1B 1..50÷10 s |
| 04/34 | — | — | 1B 0..100/5 % | — | — | — | — | 1B x4 20..180 %v | — | — |
| 04/37 | — | — | 1B 0..30÷10 s | — | — | 2B x4 10..400/10 ms | 2B x2 40..400/10 ms | — | 1B x3 0..200/10 ms | 1B x3 0..200/10 ms |
| 04/39 | — | — | — | — | — | 1B on/off | 1B on/off | — | 1B on/off | — |
| 04/3A | — | — | 1B x2 0..8 | 1B 1..8 | — | 1B 1..100 %v | 1B 0..100 %v | — | 1B 0..100 %v | 1B 0..100 %v |
| 04/3B | — | — | 1B x2 0..8 | 1B 1..8 | — | 1B 1..100 %v | 1B 0..100 %v | — | 1B 0..100 %v | 1B 0..100 %v |
| 04/3D | — | — | 1B x2 0..8 | — | — | 1B 1..100 %v | 1B 0..100 %v | — | 1B 0..100 %v | 1B 0..100 %v |
| 04/3E | — | — | 1B x2 0..8 | — | — | 1B 1..100 %v | 1B 0..100 %v | — | 1B 0..100 %v | 1B 0..100 %v |
| 04/41 | — | — | — | — | — | 1B x2 30..100/5 | — | 1B 0..100 %v | 1B 30..100 %v | — |
| 04/42 | 1B 1..6 | 1B 1..6 | — | 1B 1..6 | 1B 0..100 % | 1B 10..100 | 1B 10..100 | — | 1B 30..100 %v | 1B 30..100 %v |
| 04/43 | 1B 1..6 | 1B 1..6 | — | 1B 1..6 | 1B 0..100 % | 1B 10..100 | 1B 10..100 | — | 1B 30..100 %v | 1B 30..100 %v |
| 04/44 | — | — | — | — | — | — | — | 1B 0..100 %v | — | — |
| 04/45 | 1B 1..6 | 1B 1..6 | — | 1B 1..4 | 1B 0..100 % | 1B 10..100 | 1B 10..100 | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/46 | 1B 1..6 | 1B 1..6 | — | 1B 1..4 | 1B 0..100 % | 1B 10..100 | 1B 10..100 | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/48 | — | — | — | — | — | — | — | — | — | 1B fnlist 00,04,05 |
| 04/49 | — | — | — | — | — | — | — | 1B 0..100 %v | — | — |
| 04/4A | 1B 1..8 | 1B 1..8 | 1B x2 20..100 %v | 1B x2 1..8 | 1B 0..100 % | 1B 10..100 %v | 1B 1..100 %v | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/4B | 1B 1..8 | 1B 1..8 | 1B x2 20..100 %v | 1B x2 1..8 | 1B 0..100 % | 1B 10..100 %v | 1B 1..100 %v | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/4C | — | — | — | — | — | — | — | 1B 0..100 %v | — | — |
| 04/4D | 1B 1..8 | 1B 1..8 | — | — | — | 1B 10..100 %v | 1B 1..100 %v | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/4E | 1B 1..8 | 1B 1..8 | — | — | — | 1B 10..100 %v | 1B 1..100 %v | — | 1B 10..100 %v | 1B 10..100 %v |
| 04/4F | — | — | — | — | — | — | — | — | 1B x2 1..10 | — |
| 04/50 | — | — | 1B outlist 05,06 | — | — | — | — | — | — | — |
| 04/51 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12,16 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12 | 1B outlist 01,02,03,04,05,06,07,0B,0C,0D,0E,0F,10,11,12 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12,16 | 1B outlist 00,01,03,02,04,05,17,06,23,07,0B,0F,10,11,12 | 1B outlist 00,01,14,15,02,03,04,05,13,17,16,06,07,09,0B,0D,0E,0F,10,11,12 | 1B outlist 00,01,14,15,02,03,04,05,13,17,16,06,07,09,0B,0D,0E,0F,10,11,12 | 1B outlist idx:0E,0D,01,06,17,04,0F,10,13 | 1B outlist 00,01,02,03,04,05,13,17,06,07,09,0B,0D,0E,0F,10,11,12 | 1B outlist 23,0D,0E,01,02,03,04,05,07,09,0B,06,0F,10,11,12 |
| 04/52 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12,16 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12 | 1B outlist 01,02,03,04,05,06,0D,0E,0F,10,11,12,24 | 1B outlist 01,02,03,04,05,06,07,0B,0D,0E,0F,10,11,12,16 | 1B outlist 00,01,03,02,04,05,17,06,23,07,0B,0F,10,11,12 | — | 1B outlist 00,01,14,15,02,03,13,17,16,06,0D,0E,0F,10,11,12 | 1B outlist idx:0E,0D,01,06,17,04,0F,10,13 | — | 1B outlist 23,0D,0E,01,02,03,04,05,07,09,0B,06,0F,10,11,12 |
| 04/53 | — | — | — | 1B outlist 01,02,03,04,06,0B,0D,0E,0F,10,11,12,16 | — | — | — | — | — | 1B outlist 23,0D,0E,01,02,03,04,05,07,09,0B,06,0F,10,11,12 |
| 04/5A | 1B 0..100÷10 s | 1B 0..100÷10 s | 1B 0..30/5÷10 s | 1B 0..10 s | 1B 1..100÷10 s | 1B 1..100÷10 s | 1B 1..100÷10 s | — | 1B 1..100÷10 s | 1B 1..100÷10 s |
| 04/5B | 1B 0..250 s | 1B 0..250 s | 1B 5..250 s | 1B 0..250 s | 1B 0..250 s | 1B 1..250 s | 1B 1..250 s | 1B 5..250 s | 1B 0..250 s | 1B 1..250 s |
| 04/5C | — | — | 1B 0..50/5÷10 s | — | 1B 1..100÷10 s | 1B 1..100÷10 s | 1B 1..100÷10 s | — | 1B 1..100÷10 s | 1B 1..100÷10 s |
| 04/5E | — | — | — | — | — | — | — | — | — | 1B 2..25 %v |
| 04/5F | — | — | 1B x2 0..60÷10 s | — | — | — | — | — | — | 1B 2..25 %v |
| 04/60 | — | — | — | — | — | — | — | — | — | 1B on/off |
| 04/61 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist 01,02,03,04,05,06,07,08 | 1B modelist idx:01,03 | 1B modelist 08,01,02,03,04,07 | 1B modelist 08,01,02,04,07 |
| 04/62 | 1B modelist 01,02,03,04,05,07,08 | 1B modelist 01,02,03,04,05,07,08 | 1B modelist 01,02,03,04,05,07 | 1B modelist 01,02,03,04,05,07,08 | 1B modelist 01,02,03,04,05,07,08 | 1B modelist 01,02,03,04,07,08 | 1B modelist 01,02,03,04,07,08 | — | 1B modelist 01,02,03,04,07,08 | 1B modelist 08,01,07 |
| 04/63 | 1B modelist 09,0A,0B,07,08 | 1B modelist 09,0A,0B,07,08 | 1B modelist 09,0A,0B,0D,08 | 1B modelist 09,0A,0B,0D,08 | 1B modelist 09,0A,0B,0C,0D | 1B modelist 09,0A,0B,0C,0D | 1B modelist 09,0A,0B,0C,0D | — | 1B modelist 09,0A,0D | 1B modelist 09,0A,0D |
| 04/64 | 1B modelist 0E,0F,10,07,08 | 1B modelist 0E,0F,10,07,08 | 1B modelist 0E,0F,10,12,08 | 1B modelist 0E,0F,10,12,08 | 1B modelist 0E,0F,10,12 | 1B modelist 0E,0F,10,11,12 | 1B modelist 0E,0F,10,11,12 | 1B modelist idx:0E,0F | 1B modelist 0E,0F,12 | 1B modelist 0E,0F,12 |
| 04/65 | — | — | — | — | 1B modelist 15,16 | 1B modelist 15,16 | 1B modelist 15,16 | — | 1B modelist 15,16 | 1B modelist 15 |
| 04/66 | — | — | — | — | — | — | — | — | — | 2B 60..2500/10 ms |
| 04/68 | — | — | — | — | 1B modelist 13,16,15,14 | 1B modelist 13,16,15,14 | 1B modelist 13,16,15,14 | — | 1B modelist 13,15 | 1B modelist 13,15 |
| 04/69 | — | — | — | — | 1B modelist 13,16,15,14 | 1B modelist 13,16,15,14 | 1B modelist 13,16,15,14 | — | 1B modelist 13,15 | 1B modelist 13,15 |
| 04/6A | — | — | — | — | 1B modelist 14,15 | 1B modelist 14,15 | 1B modelist 14,15 | — | — | — |
| 04/6B | 1B modelist 17,18 | 1B modelist 17,18 | 1B modelist 17,18,19 | 1B modelist 17,18 | 1B modelist 17,18,19 | 1B modelist 00,17,18,13 | 1B modelist 00,17,18,13 | 1B modelist idx:18,17 | 1B modelist 17,18 | 1B modelist 00,17,18,19 |
| 04/6C | 1B modelist 17,18 | 1B modelist 17,18 | 1B modelist 17,18,19 | 1B modelist 17,18 | 1B modelist 17,18,19 | 1B modelist 00,17,18,13 | 1B modelist 00,17,18,13 | 1B modelist idx:18,17 | 1B modelist 17,18 | 1B modelist 00,17,18,19 |
| 04/6D | — | — | — | — | — | 1B modelist 13,16,15,14 | 1B modelist 13,16,15,14 | — | 1B modelist 14,15 | — |
| 04/6F | — | — | — | — | — | — | — | — | — | 1B modelist 0A,0F |
| 04/71 | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,06,07,0C,0D,19,0E,1A,0F,10,11,12,0B,13,14,15,16,17,18,1B,1C,21,22,23,25,26 | 1B cmdlist 00,01,05,06,07,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | — | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,19,1A | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,19,1A,27 |
| 04/72 | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,06,07,0C,0D,19,0E,1A,0F,10,11,12,0B,13,14,15,16,17,18,1B,1C,21,22,23,25,26 | 1B cmdlist 00,01,05,06,07,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | — | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,19,1A | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,19,1A,27 |
| 04/73 | — | — | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0B,0C,06,07,0D,0E,0F,10,11,12,21,22,23,24,25,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,06,07,0C,0D,19,0E,1A,0F,10,11,12,0B,13,14,15,16,17,18,1B,1C,21,22,23,25,26 | 1B cmdlist 00,01,05,06,07,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,11,12,0B,21,23,24,25,26,19,1A,1B,1C | — | — | 1B cmdlist 00,01,05,03,04,02,0C,0D,0E,0F,10,19,1A,27 |
| 04/74 | — | — | — | — | 1B cmdlist 2B,2C,27 | — | — | — | — | — |
| 04/75 | — | — | 1B text strings(2) | — | — | — | — | — | — | — |
| 04/78 | — | — | — | — | 1B modelist 17,18,19 | 1B modelist 17,18,13 | 1B modelist 17,18,13 | — | 1B modelist 17,18,13 | 1B modelist 17,18 |
| 04/79 | — | — | — | — | 1B modelist 17,18,19 | 1B modelist 17,18,13 | 1B modelist 17,18,13 | — | 1B modelist 17,18,13 | 1B modelist 17,18 |
| 04/80 | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off |
| 04/81 | 1B 0..250 s | 1B 0..250 s | 1B 5..250 s | 1B 0..250 s | 1B 0..250 s | 1B 1..250 s | 1B 1..250 s | 2B 0..65535 s | 1B 0..250 s | 1B 1..250 s |
| 04/84 | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off |
| 04/85 | 1B 0..250 s | 1B 0..250 s | 1B 5..250 s | 1B 0..250 s | 1B 0..250 s | 1B 1..250 s | 1B 1..250 s | — | 1B 0..250 s | 1B 0..250 s |
| 04/86 | — | — | — | — | 1B fnlist 10,11 | 1B fnlist 10,11 | 1B fnlist 10,11 | — | 1B fnlist 10,11 | 1B fnlist 10,11 |
| 04/88 | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off |
| 04/89 | 1B 0..20 s | 1B 0..20 s | — | 1B 0..20 s | 1B 0..250 s | 1B 1..20 s | 1B 1..20 s | — | 1B 0..200/10÷10 s | 1B 0..200÷10 s |
| 04/8A | 1B fnlist 20,21 | 1B fnlist 20,21 | — | 1B fnlist 20,21 | 1B fnlist 20,21 | 1B fnlist 20,21 | 1B fnlist 20,21 | — | 1B fnlist 20,21 | 1B fnlist 20,21 |
| 04/8C | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | — | 1B on/off | 1B on/off |
| 04/8D | 2B 10..300/5 s | 1B 10..250 s | 1B 5..50/5÷10 min | 2B 10..1200/5 s | 1B 10..250 s | 2B 10..300/5 s | 1B 10..250 s | 1B 5..250 s | 1B 10..250 s | 1B 10..250 s |
| 04/8E | 1B fnlist 30,31,32 | 1B fnlist 30,31,32 | — | 1B fnlist 31,30,32 | 1B fnlist 30,31,32 | 1B fnlist 30,31,32 | 1B fnlist 30,31,32 | 1B fnlist idx:35,31 | 1B fnlist 30,31,32 | — |
| 04/90 | — | — | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | — | 1B on/off | — |
| 04/91 | — | — | 1B 0..30÷10 s | 1B 0..30÷10 s | 1B 5..50÷10 s | 1B 5..50÷10 s | 1B 5..50÷10 s | — | 1B 5..50÷10 s | — |
| 04/92 | — | — | 1B on/off | 1B on/off | — | — | — | — | — | — |
| 04/94 | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off |
| 04/95 | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 1..100÷10 s | 1B 1..100÷10 s | 1B 0..10 s | 1B 0..100/10÷10 s | 1B 0..100÷10 s |
| 04/96 | — | — | — | — | — | 1B on/off | — | — | — | — |
| 04/98 | — | — | — | — | 1B on/off | — | — | — | — | — |
| 04/99 | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 0..10 s | 1B 1..100÷10 s | 1B 1..100÷10 s | 1B 0..10 s | 1B 0..100/10÷10 s | 1B 0..100÷10 s |
| 04/9A | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | — | 1B on/off | — |
| 04/9C | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | — |
| 04/A2 | — | — | — | — | 1B on/off | — | — | — | — | — |
| 04/A3 | — | — | — | — | — | 1B on/off | 1B on/off | — | 1B on/off | 1B on/off |
| 04/A4 | 2B x2 0..1000 pulse | 2B x2 0..1000 pulse | — | 2B 0..255 pulse | — | 2B 1..180 deg | 1B 0..30 deg | 1B 3..15 deg | 1B 0..50 | 2B 0..200 |
| 04/A7 | — | — | — | — | — | 1B 10..250 s | 1B 10..250 s | 1B 5..250 s | 1B 10..250 s | 1B 10..250 s |
| 04/AA | — | — | — | — | — | — | — | — | — | RO 2B 0..255 |
| 04/AF | — | — | — | — | — | 2B pos 0..4095 % | — | — | — | 2B 0..65535/5 |
| 04/B0 | — | — | — | — | 1B fnlist 05,04 | 1B fnlist 04,05 | 1B fnlist 04,05 | — | — | — |
| 04/B1 | 4B 100..500000/100 | 4B 100..4294967295/100 | 4B 100..4294967295/10 | 2B 0..64000/100 | 4B 0..4294967294/10 | 4B 100..500000/100 | 4B 100..4294967295/100 | 4B 250..4294967250/250 | 4B 100..4294967295/100 | 4B 0..4294967295/10 |
| 04/B2 | 4B 0..4294967295 | 4B 0..4294967295 | RO 4B 0..4294967295 | RO 2B 0..64000/100 | RO 4B 0..4294967295 | RO 4B 0..4294967295 | RO 4B 0..4294967295 | 4B 100..4294967295 | RO 4B 0..4294967295 | RO 4B 0..4294967295 |
| 04/B3 | — | — | — | — | RO 4B 0..4294967295 | RO 4B 0..4294967295 | RO 4B 0..4294967295 | 4B 100..4294967295 | RO 4B 0..4294967295 | — |
| 04/B4 | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B on/off | 1B exec | 1B on/off | 1B on/off |
| 04/D0 | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | — | RO 1B diag page | — |
| 04/D1 | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | RO 1B diag page | 1B diag page | RO 1B diag page | RO 1B diag page |
| 04/D2 | RO 2B diag page | RO 2B diag page | RO 2B diag page | RO 2B diag page | RO 2B diag page | RO 2B diag page | RO 2B diag page | 2B diag page | RO 2B diag page | RO 2B diag page |
| 04/DA | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | RO no descriptor | — | RO no descriptor | — |
| 04/DB | — | — | — | 2B x2 0..65535 | — | — | — | — | — | — |
| 04/DC | — | — | — | — | — | — | — | no descriptor | 2B x6 0..65535/10 | — |
| 04/DD | — | — | — | — | — | — | — | no descriptor | — | — |
| 04/DE | no descriptor | — | RO no descriptor | no descriptor | — | no descriptor | — | no descriptor | — | — |
| 04/DF | — | — | — | — | — | — | — | no descriptor | — | — |
| 04/E3 | — | — | 1B x2 20..100 %v | — | — | — | — | — | — | — |
| 04/EF | — | — | — | RO 2B x2 0..65535 | — | — | — | — | — | — |
| 11/80 | RO no descriptor | — | — | RO no descriptor | — | RO no descriptor | — | — | — | — |
