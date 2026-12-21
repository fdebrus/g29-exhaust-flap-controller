#!/usr/bin/env python3
"""Writes the JLCPCB upload set of the v4 board from g29_flap_can.kicad_pcb (run run_all.sh first):
bom.csv, positions.csv, Gerber + drill zip, a copy of the board file and two preview images.
Needs kicad-cli (KiCad 7); the previews also need the Python package cairosvg."""
import csv, os, shutil, subprocess, sys, tempfile, zipfile
import pcbnew

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "g29_flap_can.kicad_pcb")
OUT = os.path.normpath(os.path.join(HERE, "..", "..", "hardware", "v4-can-xiao-esp32c3", "jlcpcb"))
os.makedirs(OUT, exist_ok=True)

# LCSC number -> (comment, note). "v3" = line carried over from the v3 BOM (matched and in stock Oct 2026);
# "new" = looked up 21 Dec 2026, stock not checked: confirm when uploading.
PARTS = {
    "C970686":   ("100uF 35V SMD elec 6.3x7.7", "RVT1V101M0607 (v3)"),
    "C49678":    ("100nF 50V 0805", "CC0805KRX7R9BB104, Basic (v3)"),
    "C15850":    ("10uF 25V 0805", "CL21A106KAYNNNE, Basic (v3)"),
    "C2480":     ("SS14", "v3"),
    "C41376408": ("SMAJ20A", "SMAJ20A unidirectional (v3)"),
    "C2943015":  ("NUP2105L dual CAN ESD diode SOT-23", "new: Slkor NUP2105LT1G; pins 1, 2 = bus lines, 3 = GND; alt onsemi SZNUP2105LT1G C233494"),
    "C49318438": ("PTC 0.5A 72V 1812", "1812L050/72V (v3)"),
    "C474892":   ("Screw terminal 2P 3.5mm", "KF350-3.5-2P (v3)"),
    "C50229533": ("S8050 SOT-23", "S8050 SOT-23; 1 B, 2 E, 3 C (v3)"),
    "C17513":    ("1k 0805", "0805W8F1001T5E, Basic (v3)"),
    "C149504":   ("100k 0805", "0805W8F1003T5E, Basic (v3)"),
    "C17414":    ("10k 0805", "new: 0805W8F1002T5E, Basic"),
    "C17520":    ("2.2k 0805", "new: 0805W8F2201T5E, Basic"),
    "C17514":    ("1M 0805", "new: 0805W8F1004T5E, Basic"),
    "C7509513":  ("Female header 1x7 2.54", "DS1023-1x7SF11 (v3)"),
    "C118977":   ("TLE42744DV50 TO-252", "new: Infineon 5 V LDO, low quiescent current; pin 1 IN, tab GND, pin 3 OUT. Do not swap for a 78M05 on a permanent supply"),
    "C12084":    ("SN65HVD230DR", "new: TI 3.3 V CAN transceiver SOIC-8, Extended"),
}

board = pcbnew.LoadBoard(SRC)
rows = []
for fp in board.GetFootprints():
    ref = fp.GetReference()
    if ref.startswith("H"):
        continue
    lcsc = fp.GetProperty("LCSC") if fp.HasProperty("LCSC") else ""
    if lcsc not in PARTS:
        sys.exit(f"{ref}: no BOM entry for LCSC '{lcsc}'")
    pos = fp.GetPosition()
    rows.append(dict(ref=ref, lcsc=lcsc, fpname=str(fp.GetFPID().GetLibItemName()),
                     x=pcbnew.ToMM(pos.x), y=-pcbnew.ToMM(pos.y), rot=fp.GetOrientationDegrees() % 360))

def refkey(r):
    head = r.rstrip("0123456789AB")
    return (head, int("".join(c for c in r[len(head):] if c.isdigit()) or 0), r)

rows.sort(key=lambda r: refkey(r["ref"]))

groups = {}
for r in rows:
    groups.setdefault((r["lcsc"], r["fpname"]), []).append(r["ref"])
with open(os.path.join(OUT, "bom.csv"), "w", newline="") as f:
    w = csv.writer(f, lineterminator="\n")
    w.writerow(["Comment", "Designator", "Footprint", "LCSC Part #", "Notes"])
    for (lcsc, fpname), refs in sorted(groups.items(), key=lambda kv: refkey(kv[1][0])):
        w.writerow([PARTS[lcsc][0], ",".join(refs), fpname, lcsc, PARTS[lcsc][1]])

with open(os.path.join(OUT, "positions.csv"), "w", newline="") as f:
    w = csv.writer(f, lineterminator="\n")
    w.writerow(["Designator", "Val", "Package", "Mid X", "Mid Y", "Rotation", "Layer"])
    for r in rows:
        w.writerow([r["ref"], PARTS[r["lcsc"]][0], r["fpname"], "%.4fmm" % r["x"], "%.4fmm" % r["y"],
                    "%g" % r["rot"], "top"])

shutil.copyfile(SRC, os.path.join(OUT, "g29_flap_can.kicad_pcb"))

with tempfile.TemporaryDirectory() as tmp:
    g = os.path.join(tmp, "gerbers")
    os.makedirs(g)
    layers = "F.Cu,B.Cu,F.Paste,B.Paste,F.SilkS,B.SilkS,F.Mask,B.Mask,Edge.Cuts"
    subprocess.run(["kicad-cli", "pcb", "export", "gerbers", "--layers", layers, "-o", g + "/", "--no-protel-ext", SRC],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["kicad-cli", "pcb", "export", "drill", "-o", g + "/", "--format", "excellon",
                    "--excellon-separate-th", SRC], check=True, stdout=subprocess.DEVNULL)
    with zipfile.ZipFile(os.path.join(OUT, "g29_flap_v4_gerbers.zip"), "w", zipfile.ZIP_DEFLATED) as z:
        for name in sorted(os.listdir(g)):
            z.write(os.path.join(g, name), name)
    try:
        import cairosvg
        for name, lay, extra in (("preview_front", "F.Cu,F.SilkS,Edge.Cuts", []),
                                 ("preview_back", "B.Cu,B.SilkS,Edge.Cuts", ["--mirror"])):
            svg = os.path.join(tmp, name + ".svg")
            subprocess.run(["kicad-cli", "pcb", "export", "svg", "--layers", lay, "--exclude-drawing-sheet",
                            "--page-size-mode", "2", "-o", svg, SRC] + extra, check=True, stdout=subprocess.DEVNULL)
            cairosvg.svg2png(url=svg, write_to=os.path.join(OUT, name + ".png"), output_width=1400,
                             background_color="white")
    except ImportError:
        print("cairosvg not installed: previews not written")

print("wrote", OUT, "-", len(rows), "parts,", len(groups), "BOM lines")
