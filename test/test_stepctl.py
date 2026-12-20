"""Host test for host/stepctl.py against a fake firmware on a pty.

    python3 test/test_stepctl.py
"""
import os
import pty
import select
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "host"))
import stepctl
from stepctl import Stepper


class FakeFirmware(threading.Thread):
    """Mimics the console protocol: echo, 'ok', status line, lazy motion."""

    def __init__(self):
        super().__init__(daemon=True)
        self.master, slave = pty.openpty()
        self.port = os.ttyname(slave)
        self.pos = 0
        self.target = 0
        self.en = 0
        self.vmax = 2000.0
        self.accel = 20000.0
        self.stuck = False          # never arrive, to exercise the timeout
        self.stdin = b""

    def run(self):
        while True:
            if not self.stuck and self.pos != self.target:
                self.pos += max(-20, min(20, self.target - self.pos))   # slow fake: ~1 s per 1000
            if select.select([self.master], [], [], 0.02)[0]:
                self.stdin += os.read(self.master, 256)
                while b"\r" in self.stdin:
                    line, self.stdin = self.stdin.split(b"\r", 1)
                    os.write(self.master, line + b"\r\n")      # echo like the firmware does
                    self.reply(line.decode().strip())

    def reply(self, s):
        cmd, arg = (s[:1].upper() or "?"), s[1:]
        try:
            num = float(arg)
        except ValueError:
            if cmd in "MGSA":                       # firmware's arg guard
                os.write(self.master, ("usage: %s<number>\n" % cmd).encode())
                return
            num = 0.0

        out = "ok\n"
        if cmd == "G":
            self.target = int(num)
        elif cmd == "M":
            self.target = self.pos + int(num)
        elif cmd == "S":
            self.vmax = num
        elif cmd == "A":
            self.accel = num
        elif cmd == "E":
            self.en = int(num)
        elif cmd == "Z":
            self.pos = self.target = 0
        elif cmd == "X":
            self.target = self.pos
        elif cmd == "J":
            self.target = self.pos + int(num) * 100000000 if num else self.pos
        elif cmd == "P":
            out = ("pos %d (%.3f rev)  %s  dir 0  en %d  v %.0f/%.0f us/s  a %.0f\n" % (
                self.pos, self.pos / 3200.0, "MOVING" if self.pos != self.target else "idle",
                self.en, self.vmax, self.vmax, self.accel))
        elif cmd != "?":
            out = "? %s\n" % cmd
        os.write(self.master, out.encode())


def main():
    fw = FakeFirmware()
    fw.start()
    m = Stepper(fw.port, timeout=5.0)

    m.enable()
    assert fw.en == 1
    m.set_speed(15000)
    m.set_accel(50000)
    assert (fw.vmax, fw.accel) == (15000.0, 50000.0)

    # the exact user script shape: absolute moves that block until arrival
    t0 = time.monotonic()
    m.move(500)
    assert fw.pos == 500, fw.pos
    assert fw.pos == m.status()["pos"] and not m.status()["moving"]
    m.move(0)
    assert fw.pos == 0
    assert time.monotonic() - t0 >= 0.1, "move() returned before the move finished"

    m.move_by(300)
    assert fw.pos == 300
    m.zero()
    assert fw.pos == 0
    m.move(200)
    m.jog(1)
    assert fw.target > fw.pos

    # a move to where it already is returns at once
    m.move(200)
    assert m.status()["pos"] == 200

    # module-level sugar: the literal script from the request
    stepctl._default = m
    stepctl.set_speed(15000)
    stepctl.set_accel(50000)
    stepctl.move(500)
    stepctl.move(0)
    stepctl.sleep(0.01)
    assert fw.pos == 0

    # firmware rejections surface as ValueError
    try:
        m.cmd("G")
        raise AssertionError("bare G should have been rejected")
    except ValueError as e:
        assert "usage" in str(e), e

    # a motor that never arrives times out instead of hanging forever
    fw.stuck = True
    m.cmd("G9999")            # don't block in move(): we want to test wait()'s timeout
    try:
        m.wait(9999, timeout=0.3)
        raise AssertionError("expected TimeoutError")
    except TimeoutError:
        pass

    print("stepctl OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
