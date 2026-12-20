"""Host-side driver for the tmc2209-c3 firmware (ESP32-C3 over USB-CDC).

    from stepctl import *
    enable()
    set_speed(15000)      # microsteps/s
    set_accel(50000)      # microsteps/s^2
    move(500)             # ABSOLUTE position, blocks until the move finishes
    move(0)
    sleep(2)

Stdlib only (termios/select) -- no pyserial.
Positions are in microsteps; 3200 = one turn at 1/16 (1.8 deg motor).
The firmware is open loop: `move` returns when the pulse train ends, which is
not proof the shaft followed it.
"""
import os
import re
import select
import time
import tty
from time import sleep

__all__ = ["Stepper", "sleep", "enable", "set_speed", "set_accel", "move", "move_by",
           "zero", "stop", "jog", "status", "wait"]

# \s+ not ' ': the firmware's printf uses double spaces around the state word.
STATUS = re.compile(
    r"^pos (-?\d+) .*?\s(MOVING|idle)\s+dir (\d)\s+en (\d)\s+v ([\d.]+)/([\d.]+)"
    r"\s+us/s\s+a ([\d.]+)")


class Stepper:
    def __init__(self, port="/dev/ttyACM0", timeout=30.0):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        self.buf = b""
        self.timeout = timeout
        time.sleep(0.1)
        while select.select([self.fd], [], [], 0)[0]:   # drop boot banner / stale output
            os.read(self.fd, 4096)

    def close(self):
        os.close(self.fd)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # -- wire -------------------------------------------------------------
    def _line(self, timeout=2.0):
        end = time.monotonic() + timeout
        while b"\n" not in self.buf:
            left = end - time.monotonic()
            if left <= 0:
                raise TimeoutError("no reply from firmware (is the port the C3 console?)")
            if select.select([self.fd], [], [], left)[0]:
                self.buf += os.read(self.fd, 256)
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode(errors="replace").strip()

    def cmd(self, text):
        os.write(self.fd, (text + "\r").encode())
        while True:                                   # skip the firmware's echo
            line = self._line()
            if line == "ok":
                return
            if line.startswith("usage:") or line.startswith("?"):
                raise ValueError(line)

    def status(self):
        os.write(self.fd, b"P\r")
        while True:
            m = STATUS.match(self._line())
            if m:
                return {"pos": int(m.group(1)), "moving": m.group(2) == "MOVING",
                        "dir": int(m.group(3)), "enabled": bool(int(m.group(4))),
                        "vel": float(m.group(5)), "vmax": float(m.group(6)),
                        "accel": float(m.group(7))}

    # -- moves ------------------------------------------------------------
    def wait(self, target=None, timeout=None):
        """Block until idle (and, if given, sitting on `target`)."""
        end = time.monotonic() + (self.timeout if timeout is None else timeout)
        while True:
            st = self.status()
            if not st["moving"] and (target is None or st["pos"] == target):
                return st
            if time.monotonic() > end:
                raise TimeoutError("stuck at pos %d (target %s)" % (st["pos"], target))
            time.sleep(0.02)

    def move(self, pos, timeout=None):
        """Go to absolute microstep position and block until it arrives."""
        pos = int(pos)
        self.cmd("G%d" % pos)
        return self.wait(pos, timeout)

    def move_by(self, delta, timeout=None):
        """Relative move, also blocking (waits for the final position)."""
        st = self.status()
        return self.move(st["pos"] + int(delta), timeout)

    def enable(self, on=True):
        self.cmd("E%d" % bool(on))

    def set_speed(self, microsteps_per_s):
        self.cmd("S%d" % int(microsteps_per_s))

    def set_accel(self, microsteps_per_s2):
        self.cmd("A%d" % int(microsteps_per_s2))

    def zero(self):
        self.cmd("Z")

    def stop(self):
        self.cmd("X")

    def jog(self, direction):
        """+1 / -1 spin forever at the current speed, 0 to stop."""
        self.cmd("J%d" % (1 if direction > 0 else -1 if direction < 0 else 0))


_default = None


def _m():
    global _default
    if _default is None:
        _default = Stepper()
    return _default


def enable(on=True):
    _m().enable(on)


def set_speed(microsteps_per_s):
    _m().set_speed(microsteps_per_s)


def set_accel(microsteps_per_s2):
    _m().set_accel(microsteps_per_s2)


def move(pos, timeout=None):
    return _m().move(pos, timeout)


def move_by(delta, timeout=None):
    return _m().move_by(delta, timeout)


def zero():
    _m().zero()


def stop():
    _m().stop()


def jog(direction):
    _m().jog(direction)


def status():
    return _m().status()


def wait(target=None, timeout=None):
    return _m().wait(target, timeout)
