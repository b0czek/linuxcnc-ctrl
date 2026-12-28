#!/usr/bin/env python3
import os
import time

import hal
import linuxcnc

c, s, errors = linuxcnc.command(), linuxcnc.stat(), linuxcnc.error_channel()
h = hal.component("reduced-speed-test")
h.ready()

X, Z, C = 0, 1, 2  # joints
AXIS_X, AXIS_C = 0, 5


def wait(predicate, label, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        s.poll()
        if predicate():
            return
        time.sleep(0.002)
    raise AssertionError((label, s.position, s.interp_state, errors.poll()))


def done():
    assert c.wait_complete(8) == linuxcnc.RCS_DONE, errors.poll()


def pin(name, value):
    hal.set_p(name, str(value))


def active():
    return hal.get_value("motion.reduced-speed-active")


def velocity(joint):
    return abs(hal.get_value("joint.%d.vel-cmd" % joint))


def peak(joint, seconds):
    """Highest commanded speed of a joint over a time."""
    top, end = 0.0, time.monotonic() + seconds
    while time.monotonic() < end:
        top = max(top, velocity(joint))
        time.sleep(0.001)
    return top


def expect(actual, expected, label):
    assert abs(actual - expected) < 0.01 * expected + 1e-6, (label, actual, expected)


def limits(on):
    pin("motion.reduced-speed", int(on))
    wait(lambda: active() == on, "limits %s" % on)


def jog(joint_mode, number, joint, expected, label):
    c.jog(linuxcnc.JOG_CONTINUOUS, joint_mode, number, 1000)
    wait(lambda: velocity(joint) > 0.9 * expected, label)
    time.sleep(0.05)
    expect(peak(joint, 0.1), expected, label)
    c.jog(linuxcnc.JOG_STOP, joint_mode, number)
    wait(lambda: velocity(joint) == 0, label + " stops")
    time.sleep(0.05)


def mode(value):
    c.mode(value)
    done()


def refused(send, label):
    while errors.poll():
        pass
    send()
    assert c.wait_complete(5) == linuxcnc.RCS_ERROR, label
    wait(lambda: "inhibits" in str(errors.poll()), label + " reason")


wait(lambda: s.task_state == linuxcnc.STATE_ESTOP, "startup")
wait(lambda: hal.component_exists("halui") and hal.component_is_ready("halui"), "HALUI")
c.state(linuxcnc.STATE_ESTOP_RESET); done()
c.state(linuxcnc.STATE_ON); done()
mode(linuxcnc.MODE_MANUAL)

# Joint jogs before homing, by joint type, and the configured speeds back.
limits(True)
jog(True, X, X, 2, "reduced joint jog")
jog(True, C, C, 5, "reduced rotary joint jog")
limits(False)
jog(True, X, X, 20, "configured joint jog")

c.home(-1)
wait(lambda: all(s.homed[:3]), "homing")
c.teleop_enable(1); done()

# A request during a jog waits until it ends, and so does leaving.
c.jog(linuxcnc.JOG_CONTINUOUS, False, AXIS_X, 1000)
wait(lambda: velocity(X) > 19.9, "full speed jog")
pin("motion.reduced-speed", 1)
expect(peak(X, 0.2), 20, "jog keeps its speed")
assert not active(), "limits switched during a jog"
c.jog(linuxcnc.JOG_STOP, False, AXIS_X)
wait(active, "limits after the jog")
c.jog(linuxcnc.JOG_CONTINUOUS, False, AXIS_X, 1000)
wait(lambda: velocity(X) > 1.9, "reduced jog")
pin("motion.reduced-speed", 0)
expect(peak(X, 0.2), 2, "jog stays reduced")
assert active(), "limits dropped during a jog"
c.jog(linuxcnc.JOG_STOP, False, AXIS_X)
wait(lambda: not active(), "limits off after the jog")

# Changing the configured limits does not lift the reduced ones, and holds
# for afterwards.
limits(True)
c.maxvel(25); done()
pin("ini.x.max_velocity", 15)
time.sleep(0.1)
jog(False, AXIS_X, X, 2, "reduced axis jog")
jog(False, AXIS_C, C, 5, "reduced rotary axis jog")
mode(linuxcnc.MODE_MDI)
for line, joint, speed in (("G91 G0 X2", X, 2), ("G91 G0 C5", C, 5)):
    c.mdi(line)
    expect(peak(joint, 0.5), speed, line)
    done()
c.mdi("G90"); done()
mode(linuxcnc.MODE_MANUAL)
limits(False)
jog(False, AXIS_X, X, 15, "changed configured jog")

# The spindle: capped in both directions, below its own minimum too, and it
# holds the switch until it is off.
def speed_out():
    return hal.get_value("spindle.0.speed-out")


c.spindle(linuxcnc.SPINDLE_FORWARD, 1000); done()
expect(speed_out(), 1000, "configured spindle")
pin("motion.reduced-speed", 1)
time.sleep(0.2)
assert not active(), "limits switched with the spindle on"
expect(speed_out(), 1000, "spindle keeps its speed")
c.spindle(linuxcnc.SPINDLE_OFF); done()
wait(active, "limits after spindle off")
c.spindle(linuxcnc.SPINDLE_FORWARD, 1000); done()
wait(lambda: speed_out() == 50, "reduced spindle")

# A power feed of 10 rev/s x 1 mm would run at 10 mm/s.
pin("halui.power-feed.per-rev", 1)
pin("halui.power-feed.x.plus", 1)
wait(lambda: velocity(X) > 1.9, "reduced power feed")
expect(peak(X, 0.3), 2, "reduced power feed")
pin("halui.power-feed.x.plus", 0)
wait(lambda: velocity(X) == 0, "power feed stops")
time.sleep(0.1)
c.spindle(linuxcnc.SPINDLE_REVERSE, 1000); done()
wait(lambda: speed_out() == -50, "reduced spindle in reverse")
c.spindle(linuxcnc.SPINDLE_OFF); done()
wait(lambda: speed_out() == 0, "spindle off")
limits(False)

# No configured limit means no motion.
pin("motion.reduced-speed-linear", 0)
pin("spindle.0.reduced-speed-limit", -1)
limits(True)
c.jog(linuxcnc.JOG_CONTINUOUS, False, AXIS_X, 1000)
expect(peak(X, 0.2), 0, "zero limit jog")
c.jog(linuxcnc.JOG_STOP, False, AXIS_X)
c.spindle(linuxcnc.SPINDLE_FORWARD, 1000); done()
time.sleep(0.05)
assert speed_out() == 0, "spindle without a limit"
c.spindle(linuxcnc.SPINDLE_OFF); done()
limits(False)
pin("motion.reduced-speed-linear", 2)

# The inhibit.
mode(linuxcnc.MODE_AUTO)
c.program_open(os.path.abspath("program.ngc")); done()
pin("motion.program-inhibit", 1)
time.sleep(0.05)
refused(lambda: c.auto(linuxcnc.AUTO_RUN, 0), "run")
refused(lambda: c.auto(linuxcnc.AUTO_STEP), "step")
pin("motion.program-inhibit", 0)
time.sleep(0.05)
c.auto(linuxcnc.AUTO_RUN, 0)
wait(lambda: velocity(X) > 4, "program runs")
pin("motion.program-inhibit", 1)
expect(peak(X, 0.3), 5, "running program continues")
c.auto(linuxcnc.AUTO_PAUSE)
wait(lambda: s.paused and velocity(X) == 0, "pause")
refused(lambda: c.auto(linuxcnc.AUTO_RESUME), "resume")
refused(lambda: c.auto(linuxcnc.AUTO_STEP), "step from pause")

# A paused program counts as at rest, and keeps its speed for afterwards.
limits(True)
limits(False)
pin("motion.program-inhibit", 0)
time.sleep(0.05)
c.auto(linuxcnc.AUTO_RESUME)
wait(lambda: velocity(X) > 4.9, "resume")
pin("motion.reduced-speed", 1)
time.sleep(0.2)
assert not active(), "limits switched during a program"
pin("motion.program-inhibit", 1)
time.sleep(0.05)
c.auto(linuxcnc.AUTO_STEP)
wait(lambda: s.paused and velocity(X) == 0, "step armed in a running program")
c.abort(); done()
wait(active, "limits after the program")
mode(linuxcnc.MODE_MDI)
c.mdi("G10 L2 P1 X1"); done()
s.poll()
assert abs(s.g5x_offset[0] - 1) < 1e-9, "MDI under the inhibit"

print("reduced speed ok", flush=True)
