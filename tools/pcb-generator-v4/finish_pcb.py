import pcbnew, re

mm = pcbnew.FromMM
b = pcbnew.LoadBoard('placed.kicad_pcb')

# ---- minimal s-expression parser ----
def parse(text):
    toks = re.findall(r'\(|\)|"[^"]*"|[^\s()]+', text)
    stack = [[]]
    for t in toks:
        if t == '(':
            stack.append([])
        elif t == ')':
            x = stack.pop(); stack[-1].append(x)
        else:
            stack[-1].append(t.strip('"'))
    return stack[0][0]

ses = parse(open('board.ses').read())
def find(node, key):
    for c in node:
        if isinstance(c, list) and c and c[0] == key:
            yield c

routes = next(find(ses, 'routes'))
res = next(find(routes, 'resolution'))
scale = 1.0 / float(res[2]) / 1000.0           # units -> mm  (um / res)
def pt(x, y):
    return pcbnew.VECTOR2I(mm(float(x) * scale), mm(-float(y) * scale))

layers = {'F.Cu': pcbnew.F_Cu, 'B.Cu': pcbnew.B_Cu}
nt, nv = 0, 0
for netnode in find(next(find(routes, 'network_out')), 'net'):
    n = b.FindNet(netnode[1])
    for w in find(netnode, 'wire'):
        p = next(find(w, 'path'))
        layer, width, coords = p[1], float(p[2]) * scale, p[3:]
        xy = list(zip(coords[0::2], coords[1::2]))
        for a, c in zip(xy, xy[1:]):
            t = pcbnew.PCB_TRACK(b)
            t.SetStart(pt(*a)); t.SetEnd(pt(*c))
            t.SetWidth(mm(width)); t.SetLayer(layers[layer]); t.SetNet(n)
            b.Add(t); nt += 1
    for v in find(netnode, 'via'):
        via = pcbnew.PCB_VIA(b)
        via.SetPosition(pt(v[2], v[3]))
        via.SetWidth(mm(0.8)); via.SetDrill(mm(0.4))
        via.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); via.SetNet(n)
        b.Add(via); nv += 1
print('tracks', nt, 'vias', nv)

# ---- clean up autorouter leftovers: duplicated segments and dead-end stubs ----
def key(t):
    a, c = (t.GetStart().x, t.GetStart().y), (t.GetEnd().x, t.GetEnd().y)
    return (t.GetLayer(), t.GetNetCode(), min(a, c), max(a, c))
seen, dup = set(), []
for t in b.GetTracks():
    if t.GetClass() != 'PCB_TRACK': continue
    k = key(t)
    if k in seen: dup.append(t)
    seen.add(k)
for t in dup: b.Remove(t)

def anchored(t, p):
    """True if end p of track t touches a pad, a via or another track of its net."""
    for o in b.GetTracks():
        if o is t or o.GetNetCode() != t.GetNetCode() or o.m_Uuid == t.m_Uuid: continue
        if o.GetClass() == 'PCB_VIA':
            if o.HitTest(p): return True
        elif o.GetLayer() == t.GetLayer() and o.HitTest(p): return True
    for f in b.GetFootprints():
        for pad in f.Pads():
            if pad.GetNetCode() == t.GetNetCode() and pad.IsOnLayer(t.GetLayer()) and pad.HitTest(p): return True
    return False
stubs = 0
while True:
    dead = [t for t in b.GetTracks() if t.GetClass() == 'PCB_TRACK'
            and not (anchored(t, t.GetStart()) and anchored(t, t.GetEnd()))]
    if not dead: break
    for t in dead: b.Remove(t)
    stubs += len(dead)
print('duplicate segments removed', len(dup), 'dead-end segments removed', stubs)

# ---- drop GND tracks that hug the board edge (the ground pour connects these anyway) ----
OX, OY, W, H = 100, 100, 44, 40
def near_edge(pt, lim=0.6):
    x, y = pcbnew.ToMM(pt.x) - OX, pcbnew.ToMM(pt.y) - OY
    return min(x, W - x, y, H - y) < lim
drop = [t for t in b.GetTracks() if t.GetClass() == 'PCB_TRACK' and t.GetNetname() == 'GND'
        and (near_edge(t.GetStart()) or near_edge(t.GetEnd()))]
for t in drop: b.Remove(t)
print('edge GND tracks removed', len(drop))

# ---- ground pours on both layers ----
gnd = b.FindNet('GND')
for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
    z = pcbnew.ZONE(b); z.SetLayer(layer); z.SetNet(gnd)
    z.SetLocalClearance(mm(0.4)); z.SetMinThickness(mm(0.25))
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
    z.SetThermalReliefGap(mm(0.5)); z.SetThermalReliefSpokeWidth(mm(0.5))
    ol = z.Outline(); ol.NewOutline()
    for x, y in [(0.5, 0.5), (W - 0.5, 0.5), (W - 0.5, H - 0.5), (0.5, H - 0.5)]:
        ol.Append(mm(OX + x), mm(OY + y))
    b.Add(z)

# ---- silkscreen labels ----
def silk(txt, x, y, size=1.0, layer=pcbnew.F_SilkS):
    t = pcbnew.PCB_TEXT(b); t.SetText(txt); t.SetLayer(layer)
    if layer == pcbnew.B_SilkS: t.SetMirrored(True)
    t.SetPosition(pcbnew.VECTOR2I(mm(OX + x), mm(OY + y)))
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size))); t.SetTextThickness(mm(size * 0.15))
    b.Add(t)

for f in b.GetFootprints():
    if f.GetReference() in ("U1A", "U1B", "J1", "J2", "J3", "J4", "C4"): f.Reference().SetVisible(False)
    # references that would sit on a neighbour: moved below their part
    if f.GetReference() in ("D2", "C2"):
        dy = 2.7 if f.GetReference() == "D2" else 1.75
        f.Reference().SetPosition(pcbnew.VECTOR2I(f.GetPosition().x, f.GetPosition().y + mm(dy)))
silk("LED+ LED-", 5.25, 30.6, 0.8)
silk("BTN GND", 13.45, 30.4, 0.8)
silk("CANH CANL", 21.65, 30.4, 0.8)
silk("12V GND", 29.85, 30.4, 0.8)
silk("XIAO ESP32-C3  USB ^", 11.6, 1.5, 0.8)
silk("G29 flap v4 CAN", 11.6, 9.0, 0.9, pcbnew.B_SilkS)
silk("no CAN", 11.6, 12.0, 0.8, pcbnew.B_SilkS)
silk("termination", 11.6, 13.6, 0.8, pcbnew.B_SilkS)
pcbnew.ZONE_FILLER(b).Fill(b.Zones())
out = 'g29_flap_can.kicad_pcb'
b.Save(out)
print('drc written', pcbnew.WriteDRCReport(b, 'drc.rpt', pcbnew.EDA_UNITS_MILLIMETRES, True))
