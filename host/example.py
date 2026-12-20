"""Runnable copy of the scripting example:  python3 host/example.py"""
from stepctl import *

path = "/dev/ttyACM0"
stepper = Stepper(port=path)

stepper.enable()
stepper.set_speed(15000)      # microsteps/s
stepper.set_accel(80000)      # microsteps/s^2

while True:

    for i in range(7):
        stepper.move(500)             # absolute, blocks until the pulse train ends
        stepper.move(0)

    for i in range(3):
        stepper.move(1000)
        sleep(0.1)
        stepper.set_speed(5000)
        stepper.move(0)
        stepper.set_speed(15000)
