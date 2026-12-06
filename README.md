# tmc2209-c3

ESP32-C3 step/dir firmware for a TMC2209 standalone module (no UART — this cheap
国产 board does not support it) driving a 42 / NEMA17 stepper.

Wire it first: **[WIRING.md](WIRING.md)**.

## How it works

- `STEP` is a LEDC PWM output at 50 % duty. Step rate = PWM frequency, so pulses
  are hardware-generated and the CPU just moves the frequency along a trapezoid.
- `DIR` / `EN` are GPIOs. `EN` is active low.
- Resolution adapts (1–14 bit) with frequency: high resolution for slow crawl,
  low resolution for 25 kHz bursts.
- Motion runs at a 1 kHz task; the ramp math is `main/ramp.h`, shared with a host
  test.

## Build

```bash
export PATH=/usr/bin:$PATH                  # IDF venv is python 3.10; shell default is 3.14
. ~/.espressif/v5.5.4/esp-idf/export.sh
idf.py set-target esp32c3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

## Commands (USB Serial/JTAG console, `H` in the monitor)

| Cmd | Meaning |
|---|---|
| `E1` / `E0` | enable / disable driver (boots disabled) |
| `D1` / `D0` | direction, only while stopped |
| `S2000` | speed, µsteps/s |
| `A20000` | acceleration, µsteps/s² |
| `M3200` | relative move in µsteps (signed) |
| `G0` | absolute move |
| `X` | stop now, no ramp |
| `T1` / `T0` | start / stop ping-pong test (one turn each way, needs `E1`) |
| `W1` / `W0` | speed sweep: +40 %/s, prints rpm each second until the motor stalls |
| `J1` / `J-1` / `J0` | spin forward / reverse forever at `S`, stop |
| `Z` | zero position |
| `P` | status |

3200 µsteps = one revolution at 1/16 microstepping on a 1.8° motor.

## Test

```bash
cc -I main test/ramp_test.c -lm -o /tmp/ramp_test && /tmp/ramp_test
```

Checks the ramp: accel limit never exceeded, speed ceiling held, target never
overshot, lands within one µstep — including with 15 ms loop jitter.

## Tuning knobs

- `MICROSTEPS` in `main/main.c` must match your MS1/MS2 strapping.
- `MAX_HZ` ceiling, `MIN_HZ` floor (LEDC cannot output below ~4.8 Hz at 14 bit).
- Position is open loop. No endstops, no stall detection (needs UART).
