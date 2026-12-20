# Wiring: ESP32-C3 → TMC2209 (Zave 国产 standalone module) → 42 stepper

This module has no working UART (vendor states UART is unsupported), so the driver
runs standalone: microsteps from MS1/MS2, current from the trim pot, motion from
STEP/DIR. That is all the firmware uses.

## 1. Power

| From | To | Note |
|---|---|---|
| 12–24 V PSU `+` | driver `VM` | 5.5–38 V allowed. 12–24 V is the sane range for a 42 motor |
| 12–24 V PSU `−` | driver `GND` | (the GND next to VM) |
| C3 `3V3` | driver `VIO` | sets logic threshold to 3.3 V. Never feed 12 V here |
| 12–24 V PSU `−` | C3 `GND` | **common ground is mandatory** |

- Put a **100 µF / 35 V electrolytic across VM–GND** at the driver, leads < 10 cm.
  The module's own cap only handles the chopper, not stepper back-EMF.
- The C3 must be powered separately (USB, or 5 V from a buck off the same PSU).
  Do not put 12 V on the C3's 5V pin.
- **Never** plug or unplug the motor while VM is on.

## 2. Signals (firmware pin map, `main/main.c`)

| C3 pin | Driver pin | Direction | Note |
|---|---|---|---|
| GPIO3 | `STEP` | C3 → driver | LEDC PWM, 50 % duty; frequency = step rate |
| GPIO4 | `DIR` | C3 → driver | level = direction |
| GPIO5 | `EN` | C3 → driver | **active LOW** — low = coils energised |
| 3V3 | `VIO` | — | logic supply |
| GND | `GND` | — | next to VIO |

GPIO3/4/5 are safe on a C3 SuperMini / DevKitM-1. Avoid GPIO2/8/9 (strapping),
18/19 (native USB), 20/21 (UART0) if you re-map.

Optional belt-and-braces: 10 kΩ from `EN` to `VIO`. The TMC2209 has an internal
pulldown on EN, so between power-up and the firmware's first GPIO write the motor
can be briefly energised. The pull-up holds it off. (Firmware drives it low for
`E1`, so a 10 k pull-up does not fight it.)

## 3. Microsteps — MS1 / MS2

Vendor table for this board (it is **not** the datasheet ordering — trust the
silkscreen table, then verify):

| MS1 | MS2 | Microstep |
|---|---|---|
| 0 | 0 | 1/8 |
| 1 | 1 | 1/16 |
| 1 | 0 | 1/32 |
| 0 | 1 | 1/64 |

Firmware default is **1/16** → tie **MS1 and MS2 to VIO (3.3 V)**, either with
jumpers on the header or by soldering the pads if the board has them.
`MS3` → GND (stealthChop; spreadCycle is louder and needs more current).
`CLK` / `NC` → leave floating.

Calibration check after first power-up:

```
E1
M3200        # 3200 µsteps = 1 turn at 1/16 on a 1.8° motor
```

Shaft does exactly **one revolution** → correct. Four revolutions → you are at
1/64; change `MICROSTEPS` in `main/main.c` or re-strap MS1/MS2.

## 4. Motor coils

| Driver | Motor |
|---|---|
| `M1A` / `M1B` | coil A |
| `M2A` / `M2B` | coil B |

On a 4-wire 42 motor, find the pairs with a multimeter: a **few ohms** between the
two wires of a coil, **open circuit** across coils. Typical NEMA17 colouring is
black+green = A, red+blue = B — verify, do not trust it.

Getting this wrong is the #1 failure: the motor buzzes, vibrates, or holds torque
but does not rotate.

Direction: TMC2xxx drivers are historically DIR-inverted vs an A4988, so "positive
steps" may turn the way you do not expect. Fix in software (`D0` / `D1`, or send a
negative `M`) or by swapping the two wires of **one** coil.

## 5. Current (the trim pot)

Set current with the pot; there is no UART to do it in software.

Watterott's SilentStepStick formula for TMC2209 gives
`I_RMS ≈ Vref / 2.5 V × 1.77 A ≈ 0.71 × Vref`, i.e. `0.85 V ≈ 0.6 A`,
`1.1 V ≈ 0.78 A`. Measure Vref at the pot wiper with the driver powered, motor
connected, driver disabled (`E0`).

- Start at **half the motor's rated current** (typical 42 motor: 1.0–1.7 A rated →
  0.5–0.8 A RMS). This board is rated 2 A max, **1.2 A recommended**.
- Clones can use a different sense resistor, so treat the formula as a starting
  point. Raise in 0.1 V steps only if you actually lose steps; back off if the
  heatsink goes past ~80 °C.
- The chip self-limits and thermally shuts down around 150 °C, but the module's
  regulator and MOSFETs can die first. Heatsink on, airflow on.

## 6. Flash and first run

```bash
. ~/.espressif/v5.5.4/esp-idf/export.sh     # needs python3 = 3.10 on PATH
idf.py -p /dev/ttyACM0 flash monitor
```

If `export.sh` complains about a missing `idf5.5_py3.14_env`, your shell's
`python3` is 3.14; run `export PATH=/usr/bin:$PATH` first (that is 3.10).

```
E1            # energise
J1            # spin one way forever at S (J-1 reverse, J0 stop)
S2000         # 2000 µsteps/s = 0.625 rev/s
A20000        # 20000 µsteps/s² ramp
M3200         # one turn forward
M-3200        # back
T1            # or: sweep back and forth on its own until T0
P             # status
E0            # de-energise (motor goes free)
```

Nothing moves on its own: the driver boots **disabled** and the only input is the
USB console. Any serial terminal works on `/dev/ttyACM0` (`tio`, `picocom`,
`idf.py monitor` — USB-CDC ignores the baud rate). No terminal handy:

```bash
stty -F /dev/ttyACM0 raw 115200
cat /dev/ttyACM0 &                     # watch replies in this shell
printf 'E1\r' > /dev/ttyACM0
printf 'T1\r' > /dev/ttyACM0           # motor sweeps
printf 'T0\r' > /dev/ttyACM0           # stop
```

## 7. BOOT button (on-board, no wiring)

The C3's BOOT button is GPIO9 (active low, internal pull-up enabled in
firmware). Short-press it at runtime to toggle:

- **auto mode ON** — the driver energises itself and runs the `host/example.py`
  sequence for ever: 7 × (500 → 0) µsteps, then 3 × (1000 → 100 ms → return at
  half speed). Console move commands are locked out; `P` still reports.
- **auto mode OFF** — stops where it is, console control returns.

Holding BOOT during power-up still enters the ROM download mode, as always.

## 8. Top speed sweep

The firmware ceiling is 100 000 µsteps/s (= 1875 rpm at 1/16), so the motor is
the limit, not the step generator. To find where it actually stalls:

```
E1
W1        # starts at 500 us/s, +40 %/s, prints "sweep <us/s> = <rpm>" every second
W0        # stop; note the last rpm before the shaft stopped tracking
```

Judge "stall" by eye: the shaft stops advancing while the driver keeps buzzing.
Then set the working speed to ~70 % of that: `S<us/s>`.

Expected ceiling for a 42×40 / 0.4 N·m motor like the A0022 (1.5 A/phase,
3.8 mH, Kt ≈ 0.27 N·m/A ≈ 2.8 V per rev/s of back-EMF):

| VM | realistic no-load top speed |
|---|---|
| 12 V | 250–300 rpm (≈ 13–16 kHz at 1/16) |
| 24 V | 450–500 rpm (≈ 24–27 kHz at 1/16) |
| 36 V | 650–750 rpm |

Raising VM, not the firmware, is what buys speed here — back-EMF at 500 rpm is
already ~23 V, so a 12 V supply physically cannot get there. Above ~110 rpm the
winding inductance (3.8 mH, τ = L/R = 1.7 ms) starts to limit current, which is
why 24 V is the sensible minimum for this motor.

The driver is set to ≤1.2 A RMS against a 1.5 A motor, so you get ~80 % of the
datasheet torque (≈ 0.32 N·m) — that is the board's rating, not a mistake.

Note: a "42" stepper is a 42 mm frame, i.e. NEMA 17 class. NEMA 42 is a 110 mm
frame motor (3–12 N·m) and would need a different driver entirely.

## 9. Failure cheat sheet

| Symptom | Cause |
|---|---|
| Motor buzzes / vibrates, no rotation | coil pairing wrong, or only one coil connected |
| Nothing at all, no holding torque | `EN` still high (`E1`?), or VIO not powered |
| Holds torque but ignores STEP | STEP not on the pin you think (LEDC pin map), or GND not common |
| Turns 4× the commanded angle | microstep strapping (1/64 instead of 1/16) |
| Turns the wrong way | DIR sense — swap sign in software or one coil's wires |
| Random stalls at speed | current too low, or `S` too high for the motor's torque curve |
| Resets/glitches at high speed | no bulk cap on VM, shared ground too thin, PSU sagging |
