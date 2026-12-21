import pcbnew, sys

# G29 exhaust flap controller - board v4 (CAN/UDS). XIAO ESP32-C3, SN65HVD230 CAN transceiver on
# the car's diagnostic CAN, wired push button with indicator LED, low-quiescent 5 V regulator.
# Nothing connects to the flap actuator: no relay, no PWM output, no 433 MHz receiver.

FP = "/usr/share/kicad/footprints/"
board = pcbnew.BOARD()
board.GetDesignSettings().SetCopperLayerCount(2)

OX, OY = 100.0, 100.0          # board origin (mm)
W, H = 53.0, 40.0              # board size (mm)
mm = pcbnew.FromMM

nets = {}
def net(name):
    if name not in nets:
        n = pcbnew.NETINFO_ITEM(board, name)
        board.Add(n)
        nets[name] = n
    return nets[name]

def place(lib, name, ref, value, x, y, rot=0, pads=None, lcsc=""):
    fp = pcbnew.FootprintLoad(FP + lib + ".pretty", name)
    if fp is None:
        sys.exit(f"missing footprint {lib}:{name}")
    fp.SetReference(ref)
    fp.SetValue(value)
    fp.SetPosition(pcbnew.VECTOR2I(mm(OX + x), mm(OY + y)))
    fp.SetOrientationDegrees(rot)
    if lcsc:
        fp.SetProperty("LCSC", lcsc)
    board.Add(fp)
    if pads:
        for p in fp.Pads():
            n = pads.get(p.GetNumber())
            if n:
                p.SetNet(net(n))
    return fp

R0805 = ("Resistor_SMD", "R_0805_2012Metric")
C0805 = ("Capacitor_SMD", "C_0805_2012Metric")
SMA   = ("Diode_SMD", "D_SMA")
SOT23 = ("Package_TO_SOT_SMD", "SOT-23")
CPE   = ("Capacitor_SMD", "CP_Elec_6.3x7.7")
TB2   = ("TerminalBlock_Phoenix", "TerminalBlock_Phoenix_PT-1,5-2-3.5-H_1x02_P3.50mm_Horizontal")
S7    = ("Connector_PinSocket_2.54mm", "PinSocket_1x07_P2.54mm_Vertical")

# ---------------- module ----------------
# Seeed XIAO ESP32-C3, USB toward the top edge. Left: D0..D6, right: 5V GND 3V3 D10 D9 D8 D7
#   D1 GPIO3 VSENSE, D2 GPIO4 BTN, D3 GPIO5 CAN_RX, D4 GPIO6 CAN_TX, D5 GPIO7 CAN_STB, D10 GPIO10 LED
place(*S7, "U1A", "XIAO left", 4.0, 4.0, 0,
      {"2": "VSENSE", "3": "BTN", "4": "CAN_RX", "5": "CAN_TX", "6": "CAN_STB"}, lcsc="C7509513")
place(*S7, "U1B", "XIAO right", 19.24, 4.0, 0,
      {"1": "+5V_X", "2": "GND", "3": "+3V3", "4": "LED_DRV"}, lcsc="C7509513")

# ---------------- CAN transceiver ----------------
# SN65HVD230 SOIC-8: 1 D (TXD), 2 GND, 3 VCC, 4 R (RXD), 5 Vref (not connected), 6 CANL, 7 CANH,
# 8 Rs (low = high speed, high = standby). R13 holds Rs high while the XIAO sleeps or boots.
# No termination resistor on purpose: the board is a stub on a bus the car already terminates.
place("Package_SO", "SOIC-8_3.9x4.9mm_P1.27mm", "U3", "SN65HVD230", 27.5, 7.0, 0,
      {"1": "CAN_TX", "2": "GND", "3": "+3V3", "4": "CAN_RX", "6": "CANL", "7": "CANH", "8": "CAN_STB"},
      lcsc="C12084")
place(*R0805, "R13", "10k", 33.5, 3.0, 0, {"1": "+3V3", "2": "CAN_STB"}, lcsc="C17414")
place(*C0805, "C5", "100n", 27.5, 12.2, 0, {"1": "+3V3", "2": "GND"}, lcsc="C49678")
# NUP2105L-type dual CAN ESD diode, SOT-23: 1 and 2 = bus lines, 3 = GND
place(*SOT23, "D3", "NUP2105L", 25.5, 27.6, 0, {"1": "CANH", "2": "CANL", "3": "GND"}, lcsc="C2943015")

# ---------------- power ----------------
place("Fuse", "Fuse_1812_4532Metric", "F1", "PTC 0.5A", 37.6, 35.6, 0,
      {"1": "+12V_IN", "2": "+12V_F"}, lcsc="C49318438")
place(*SMA, "D1", "SS14", 44.6, 35.6, 180, {"1": "+12V", "2": "+12V_F"}, lcsc="C2480")       # pad 1 = cathode
place(*SMA, "D2", "SMAJ20A", 48.8, 28.5, 90, {"1": "+12V", "2": "GND"}, lcsc="C41376408")    # TVS, pad 1 = cathode
place(*CPE, "C1", "100u 35V", 41.0, 27.0, 90, {"1": "+12V", "2": "GND"}, lcsc="C970686")
# 5 V regulator, TO-252: pin 1 in, tab ground, pin 3 out. TLE42744DV50 (about 0.1 mA quiescent) for a
# permanent supply; it needs >= 22 uF with ESR <= 3 ohm on the output: C8 + C4.
place("Package_TO_SOT_SMD", "TO-252-2", "U2", "TLE42744DV50", 41.5, 17.2, 0,
      {"1": "+12V", "2": "GND", "3": "+5V"}, lcsc="C118977")
place(*C0805, "C2", "100n", 32.9, 14.2, 0, {"1": "+12V", "2": "GND"}, lcsc="C49678")
place(*C0805, "C3", "100n", 32.9, 18.8, 0, {"1": "+5V", "2": "GND"}, lcsc="C49678")
place(*C0805, "C4", "10u", 32.9, 22.2, 0, {"1": "+5V", "2": "GND"}, lcsc="C15850")
place(*CPE, "C8", "100u 35V", 41.0, 7.0, 90, {"1": "+5V", "2": "GND"}, lcsc="C970686")
place(*SMA, "D6", "SS14", 27.5, 17.5, 0, {"1": "+5V_X", "2": "+5V"}, lcsc="C2480")           # pad 1 = cathode, toward the XIAO

# ---------------- push button input ----------------
# J3: button between BTN and GND. R15 pull-up, R14 + C6 filter and protect the GPIO.
place(*R0805, "R15", "10k", 3.5, 23.2, 0, {"1": "+3V3", "2": "BTN"}, lcsc="C17414")
place(*R0805, "R14", "1k", 7.2, 23.2, 0, {"1": "BTN", "2": "BTN_IN"}, lcsc="C17513")
place(*C0805, "C6", "100n", 10.9, 23.2, 0, {"1": "BTN", "2": "GND"}, lcsc="C49678")

# ---------------- supply voltage sense ----------------
place(*R0805, "R17", "1M", 14.6, 23.2, 0, {"1": "+12V", "2": "VSENSE"}, lcsc="C17514")
place(*R0805, "R18", "100k", 18.3, 23.2, 0, {"1": "VSENSE", "2": "GND"}, lcsc="C149504")
place(*C0805, "C7", "100n", 3.5, 26.6, 0, {"1": "VSENSE", "2": "GND"}, lcsc="C49678")

# ---------------- indicator LED driver ----------------
# J4: LED+ = 12 V through R16, LED- switched to ground by Q1.
place(*R0805, "R5", "1k", 7.2, 26.6, 0, {"1": "LED_DRV", "2": "Q1_B"}, lcsc="C17513")
place(*R0805, "R6", "100k", 10.9, 26.6, 0, {"1": "Q1_B", "2": "GND"}, lcsc="C149504")
place(*SOT23, "Q1", "S8050", 15.5, 27.5, 0, {"1": "Q1_B", "2": "GND", "3": "LED_K"}, lcsc="C50229533")  # 1 B, 2 E, 3 C
place(*R0805, "R16", "2k2", 20.0, 27.3, 0, {"1": "+12V", "2": "LED_A"}, lcsc="C17520")

# ---------------- connectors (wire entry toward the bottom edge) ----------------
place(*TB2, "J4", "LED", 3.5, 35.0, 0, {"1": "LED_A", "2": "LED_K"}, lcsc="C474892")
j3 = place(*TB2, "J3", "BTN", 11.7, 35.0, 0, {"1": "BTN_IN", "2": "GND"}, lcsc="C474892")
place(*TB2, "J2", "CAN", 19.9, 35.0, 0, {"1": "CANH", "2": "CANL"}, lcsc="C474892")
j1 = place(*TB2, "J1", "PWR", 28.1, 35.0, 0, {"1": "+12V_IN", "2": "GND"}, lcsc="C474892")
# ground pins of the terminals: solid connection to the pour (thermal spokes come out starved here)
for fp in (j1, j3):
    for p in fp.Pads():
        if p.GetNetname() == "GND":
            p.SetZoneConnection(pcbnew.ZONE_CONNECTION_FULL)

# ---------------- mounting holes (M2.5) ----------------
def hole(ref, x, y, d=2.7):
    fp = pcbnew.FOOTPRINT(board)
    fp.SetReference(ref); fp.SetValue("M2.5")
    fp.Reference().SetVisible(False); fp.Value().SetVisible(False)
    fp.SetPosition(pcbnew.VECTOR2I(mm(OX + x), mm(OY + y)))
    p = pcbnew.PAD(fp)
    p.SetAttribute(pcbnew.PAD_ATTRIB_NPTH); p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
    p.SetSize(pcbnew.VECTOR2I(mm(d), mm(d))); p.SetDrillSize(pcbnew.VECTOR2I(mm(d), mm(d)))
    p.SetLayerSet(pcbnew.LSET.AllCuMask().AddLayer(pcbnew.F_Mask).AddLayer(pcbnew.B_Mask))
    p.SetPosition(fp.GetPosition())
    fp.Add(p); board.Add(fp)
for ref, (x, y) in {"H1": (50.0, 3.5), "H2": (23.0, 23.8), "H3": (50.0, 36.5)}.items():
    hole(ref, x, y)

# ---------------- board outline ----------------
pts = [(0, 0), (W, 0), (W, H), (0, H)]
for a, b in zip(pts, pts[1:] + pts[:1]):
    s = pcbnew.PCB_SHAPE(board)
    s.SetShape(pcbnew.SHAPE_T_SEGMENT)
    s.SetLayer(pcbnew.Edge_Cuts)
    s.SetWidth(mm(0.1))
    s.SetStart(pcbnew.VECTOR2I(mm(OX + a[0]), mm(OY + a[1])))
    s.SetEnd(pcbnew.VECTOR2I(mm(OX + b[0]), mm(OY + b[1])))
    board.Add(s)

# ---------------- routing keep-out ring along the board edge (0.6 mm, both layers) ----------------
def keepout(x0, y0, x1, y1):
    z = pcbnew.ZONE(board)
    z.SetIsRuleArea(True); z.SetDoNotAllowTracks(True); z.SetDoNotAllowVias(True)
    z.SetDoNotAllowCopperPour(False); z.SetDoNotAllowPads(False); z.SetDoNotAllowFootprints(False)
    z.SetLayerSet(pcbnew.LSET.AllCuMask(2))
    for px, py in [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]:
        z.AppendCorner(pcbnew.VECTOR2I(mm(OX + px), mm(OY + py)), -1)
    board.Add(z)
E = 0.6
keepout(0, 0, W, E); keepout(0, H - E, W, H); keepout(0, 0, E, H); keepout(W - E, 0, W, H)

out = sys.argv[1] if len(sys.argv) > 1 else "placed.kicad_pcb"
board.Save(out)
print("saved", out, "footprints:", len(board.GetFootprints()))
