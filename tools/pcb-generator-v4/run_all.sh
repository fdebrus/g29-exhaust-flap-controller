#!/usr/bin/env bash
# Regenerates the v4 board: place -> autoroute (freerouting 2.x) -> ground pour -> DRC.
# Needs KiCad 7 (pcbnew Python module) and Java 21. Set FREEROUTING_JAR to the freerouting jar path.
set -e
cd "$(dirname "$0")"
python3 build_pcb.py > /dev/null
python3 - <<'P'
import pcbnew
b=pcbnew.LoadBoard('placed.kicad_pcb')
nc=b.GetDesignSettings().m_NetSettings.m_DefaultNetClass
nc.SetTrackWidth(pcbnew.FromMM(0.3)); nc.SetClearance(pcbnew.FromMM(0.2))
nc.SetViaDiameter(pcbnew.FromMM(0.8)); nc.SetViaDrill(pcbnew.FromMM(0.4))
b.Save('placed.kicad_pcb')
pcbnew.ExportSpecctraDSN(b,'board.dsn')
P
python3 - <<'P'
p='board.dsn'; t=open(p).read()
s=t.index('(class kicad_default'); seg=t[s:]; d=0
for i,ch in enumerate(seg):
    d+= ch=='('; d-= ch==')'
    if ch==')' and d==0: break
cls=seg[:i+1]; power=['+12V','+5V','GND']
sig=[n for n in cls.split('"')[2].split('(circuit')[0].split() if n not in power]
via='(circuit (use_via Via[0-1]_800:400_um))'
new=f'(class kicad_default "" {" ".join(sig)} {via} (rule (width 300) (clearance 200.1)))\n    (class power {" ".join(power)} {via} (rule (width 600) (clearance 200.1)))'
open(p,'w').write(t[:s]+new+seg[i+1:])
P
# The autorouter is not deterministic and now and then leaves a net open or a clearance error.
# Route, finish and check; try again until the DRC report has nothing but KiCad's library notes.
for attempt in 1 2 3 4 5 6; do
  rm -f board.ses
  timeout 900 java -jar "${FREEROUTING_JAR:-freerouting.jar}" --gui.enabled=false -de board.dsn -do board.ses -mp 60 > fr.log 2>&1
  grep -o '"incomplete_count": [0-9]*' fr.log | tail -1
  python3 finish_pcb.py
  bad=$(grep '^\[' drc.rpt | grep -vc '^\[lib_footprint_issues\]' || true)
  open=$(grep -o 'Found [0-9]* unconnected pads' drc.rpt | grep -o '[0-9]*')
  if [ "$bad" = "0" ] && [ "$open" = "0" ]; then echo "attempt $attempt: DRC clean"; exit 0; fi
  echo "attempt $attempt: $bad DRC violation(s), $open unconnected pad(s) - routing again"
done
echo "no clean result after 6 attempts" >&2
exit 1
