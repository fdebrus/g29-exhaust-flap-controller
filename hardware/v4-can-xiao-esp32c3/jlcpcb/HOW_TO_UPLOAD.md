# JLCPCB upload set (board v4, CAN/UDS)

Files: `g29_flap_v4_gerbers.zip`, `bom.csv`, `positions.csv`. Regenerate with
`tools/pcb-generator-v4/export_jlc.py`.

Order: 2 layers, 1.6 mm, 5 pcs, default options. PCB Assembly -> **Standard** (terminals and
socket strips are through-hole), assemble 2 boards, top side only.

## Parts matching

Lines marked `(v3)` in the BOM notes are the parts already matched for board v3 (in stock
October 2026). Lines marked `new` were looked up on 21 December 2026 and **their stock was not
checked**: confirm each one in the JLC parts matching step.

- **U3** SN65HVD230DR, C12084 (TI). There is also a Tokmas part with the same name (C5342107)
  and a higher standby current: not the one meant here.
- **U2** TLE42744DV50, C118977. Stock is small; if it is out, pre-order it or fit U2 by hand.
  Do not accept a 78M05 as a substitute (see the board README).
- 10k 0805, C17414 (Basic).

Not in the files (hand-soldered): the XIAO ESP32-C3.

## Placement preview

This board has **not been through a JLC upload yet**. Check every polarised part in the
placement preview:

- Same footprints and rotations as on v3, expected right without correction: C8 ("+" at the
  bottom), D6 (bar toward the left), Q1, U2, U3 (pin-1 dot top-left), the terminals (wire
  openings toward the bottom edge).
- **D2** (TVS) lies flat here, where v3 had it upright: its bar (cathode, pad 1) must be on
  the **left**, toward the 12V terminal.

Check the DFM report a few hours after ordering before production starts.
