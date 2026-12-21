# Control over the diagnostic bus (board v4)

Instead of cutting the actuator's signal wire, board v4 asks the engine computer (DME) to open
the flap with the DME's own diagnostic job, over the car's diagnostic CAN (D-CAN, the pair on
OBD pins 6 and 14). Nothing is connected to the actuator and no wire is cut.

**Status: not yet tried on a car, nor on the hardware.** The bus rules are tested against a
simulated car (`firmware/g29_exhaust_flap_can/test/host_test.cpp`), and the sketch compiles
against Arduino-ESP32 2.0.9 for the XIAO ESP32-C3 (compiled only: not linked, not flashed).
Do the bench sequence below before trusting it.

## Where the commands come from

The open-source head-unit apps [cauliflowermossgrape/idrive7-apps](https://github.com/cauliflowermossgrape/idrive7-apps)
(`apps/live_adjustments`, read 21 Dec 2026) drive the flap the same way from the iDrive 7 head unit.
Their author reports it working on one car with a Bosch MG1 DME and on a G20 320i (B48).

| What | Bytes (UDS, to the DME at address `0x12`) | Status |
| ---- | ----------------------------------------- | ------ |
| Open | `2F 60 FD 03 03 E8` (set point 10 %) | From that project; not tried here |
| Hand back to the DME | `2F 60 FD 00` | From that project; not tried here |
| Read commanded % / position | `22 62 FD` / `22 64 FD` | From that project; not tried here |
| Open / hand back on an MHD-flashed DME | `2F 02 01` / `2F 02 00` | Captured by that project on an MHD+ S58; **untested on a B58** |

Notes from the same source:
- The DME drops a tester's command by itself after about 20 s, so "open" has to be re-sent.
- BMW's description of the job allows only the set points 8-12 % (open), 28-32 %, 48-52 % and
  88-92 % (closed); others can set fault codes. The firmware only ever sends 10 %.
- The app sends `2F` without opening an extended diagnostic session first.
- Still open in that project too: preconditions, behaviour under load, behaviour when the session drops.

Bus details, **from memory and from public write-ups, to be confirmed with the listen-only step**:
D-CAN at 500 kbit/s, 11-bit identifiers, BMW extended addressing: request on `0x6F1` with the
target address as first byte, reply on `0x612` with `0xF1` as first byte. "Open" on the wire is
`6F1  12 06 2F 60 FD 03 03 E8`. Engine speed is read with the legislated OBD-II request
`7DF  02 01 0C`, answered on `7E8`.

Whether the DME accepts the job from D-CAN (and not only from the head unit), on this car, with
its MHD tune, is the main unknown.

## What the firmware does

- One press: OEM -> OPEN, only with the engine running. Next press: OPEN -> OEM.
- While OPEN it asks the engine speed and re-sends "open" every 5 s.
- Button LED: lit = the DME accepted "open" and it is being held; slow blink = engine stopped,
  waiting (auto start/stop); three quick blinks = refused or given up.
- It always starts in OEM. Nothing is remembered across a sleep or a power cycle.

It is silent in every other situation:

| Situation | Behaviour |
| --------- | --------- |
| OEM | Deep sleep, transceiver in standby. Wakes on the button only. |
| Power-up | Nothing is sent. |
| Press with the car asleep or the engine off | Two engine-speed requests at most, then silent. |
| Engine stops while OPEN | No more commands to the DME; engine speed still asked for 2 minutes, then OEM. |
| Car stops answering | OEM after 3 unanswered cycles (15 s). |
| Another tester on the bus (coding app, flashing tool, workshop) | Silent at once, and for 60 s after its last frame. A press is refused. |
| Before the first frame after a press | Listens 0.3 s; any diagnostic traffic counts as another tester. |
| Button stuck or a latching switch left closed | Sleeps until it is released; that wake does nothing. |

Fail-safe: if the board dies, the DME takes the flap back within about 20 s.

**Before flashing the DME or the gearbox (MHD, xHP), cut the board's supply** (a switch in its
12 V wire, or pull the terminal). The back-off above is a second line of defence, not the first.

Not supported: forced close (with a catless downpipe there is no reason to hold the flap shut),
and latching switches (the button must be momentary).

## First tests on the car

Set `BENCH_MODE = true`, flash, connect a laptop to the XIAO's USB port, serial monitor at
115200. In this mode the board never sleeps and takes one-letter commands. Engine off, ignition on:

1. `l` - listen only. Expected: nothing at all. If frames with identifiers `6xx` or `7Dx-7Ex`
   appear by themselves, stop: the "bus free" check would then refuse every press, and the
   assumption that D-CAN is idle is wrong for this car.
2. `n` then `p` - engine speed. Expected: `0 rpm`. Proves bit rate, wiring and that the gateway answers.
3. `r` - reads `62FD` and `64FD`. Expected: two positive replies. Proves the addressing and
   that this DME has the flap job. A refusal shows its code (NRC).
4. Engine running, someone at the tailpipe: `o`. Expected: `open: OK`, the flap opens, and
   closes again by itself after about 20 s. `x` hands it back at once.
5. If `o` is refused: note the NRC, set `FLAP_PROTOCOL` to `MHD_2F02` and repeat step 4.
6. `b` (same as the button): the flap must stay open for minutes. Switch the engine off: the
   frame counter shown by `s` must stop rising after the grace time.
7. Read the fault memory.
8. `BENCH_MODE = false`, flash again, and measure the supply current asleep (estimate: 0.5-0.7 mA).

## Other uses of what was learned

For the PWM route (board v3): BMW's own job calls 10 % "open" and 90 % "closed". That may be
the low-side on-time, which would agree with the kit's levels (87 % high = open) in
[findings.md](findings.md), or the reverse of the firmware placeholder. One more reason to
measure the wire before choosing. The kit's fixed 50 % "Auto" sits in BMW's 48-52 %
"workshop position" band.
