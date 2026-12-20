"""Runnable copy of the scripting example:  python3 host/example.py"""
from stepctl import *

enable()
set_speed(15000)      # microsteps/s
set_accel(50000)      # microsteps/s^2
move(500)             # absolute, blocks until the pulse train ends
move(0)
sleep(2)
