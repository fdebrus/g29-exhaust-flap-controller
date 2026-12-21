# PCB generator (v4, CAN/UDS)

Regenerates `hardware/v4-can-xiao-esp32c3` from Python. Same method as `../pcb-generator` (v3).

Requirements: KiCad 7 (with the `pcbnew` Python module and standard footprint libraries),
Java 21, [freerouting](https://github.com/freerouting/freerouting) 2.x; `cairosvg` (pip) for the previews.

```bash
FREEROUTING_JAR=/path/to/freerouting-2.1.0.jar ./run_all.sh   # place, route, pour, DRC
python3 export_jlc.py                                         # BOM, positions, Gerbers, previews
```

- `build_pcb.py` - footprints, positions, nets, board outline, edge keep-out ring (the netlist lives here)
- `run_all.sh` - design rules (0.3 mm signal / 0.6 mm power, 0.2 mm clearance), Specctra export, autorouting, finishing
- `finish_pcb.py` - imports the routes, adds ground pours and silkscreen, runs DRC
- `export_jlc.py` - writes `hardware/v4-can-xiao-esp32c3/jlcpcb/` (the BOM table with the LCSC numbers lives here)

Output of `run_all.sh`: `g29_flap_can.kicad_pcb` and `drc.rpt` in this folder.

DRC on the current board: 0 errors, 0 warnings (apart from KiCad's "library not configured"
notes), 0 unconnected pads. The autorouter reports two connections left open; they are ground
connections closed by the pours, which is what the DRC result confirms.
