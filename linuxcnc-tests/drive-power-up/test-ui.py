#!/usr/bin/env python3
import time

import hal
import linuxcnc

c, s, errors = linuxcnc.command(), linuxcnc.stat(), linuxcnc.error_channel()
h = hal.component("drive-power-up-test")
h.newpin("spindle-ack", hal.HAL_BIT, hal.HAL_OUT)
h.newpin("spindle-request", hal.HAL_BIT, hal.HAL_IN)
h.ready()
hal.new_sig("ack", hal.HAL_BIT)
hal.connect("drive-power-up-test.spindle-ack", "ack")
hal.connect("spindle.0.availability-ack", "ack")
hal.new_sig("request", hal.HAL_BIT)
hal.connect("drive-power-up-test.spindle-request", "request")
hal.connect("spindle.0.availability-request", "request")

ack_spindle = True
wheel = {"joint.0": 0, "axis.x": 0}


def poll():
    h["spindle-ack"] = h["spindle-request"] and ack_spindle
    s.poll()


def wait(predicate, label, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        poll()
        if predicate():
            return
        time.sleep(0.001)
    raise AssertionError((label, s.task_state, s.powering_up, errors.poll()))


def hold(predicate, label, seconds=0.2):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        poll()
        assert predicate(), (label, s.task_state, s.powering_up, errors.poll())
        time.sleep(0.001)


def pin(name, value):
    hal.set_p(name, str(value))


def get(name):
    return hal.get_value(name)


def on():
    return s.task_state == linuxcnc.STATE_ON


def turning_on():
    return not on() and s.powering_up and get("motion.powering-up")


def amps():
    return get("joint.0.amp-enable-out") and get("joint.1.amp-enable-out")


def off():
    return not on() and not s.powering_up and not amps()


def state(value):
    c.state(value)
    wait(lambda: s.echo_serial_number == c.serial, "state command")


def turn(pins):
    """Turns the wheel of the joint and of the axis."""
    for name in pins:
        wheel[name] += 100
        pin(name + ".jog-counts", wheel[name])


def messages():
    texts = []
    while True:
        message = errors.poll()
        if not message:
            return texts
        texts.append(message[1])


def expect_message(text):
    found = []

    def arrived():
        found.extend(messages())
        return any(text in message for message in found)

    wait(arrived, text)


def position():
    return get("joint.0.motor-pos-cmd")


wait(lambda: s.task_state == linuxcnc.STATE_ESTOP, "startup")
state(linuxcnc.STATE_ESTOP_RESET)

# Nothing configured: on right away.
state(linuxcnc.STATE_ON)
wait(on, "on without configuration", 0.5)
assert amps() and not s.powering_up
state(linuxcnc.STATE_OFF)
wait(off, "off")

# Drives that report when they are ready: amplifiers on, nothing moves.
pin("motion.drives-ready", 0)
state(linuxcnc.STATE_ON)
wait(lambda: turning_on() and amps(), "turning on")
messages()
start = position()
turn(wheel)
c.jog(linuxcnc.JOG_INCREMENT, True, 0, 10, 5)
c.home(0)
hold(lambda: turning_on() and amps() and position() == start, "refused while turning on")
assert not s.homed[0]
messages()
# A mode chosen meanwhile holds.
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()
pin("motion.drives-ready", 1)
wait(on, "on once ready")
hold(lambda: on() and position() == start, "wheel turns are not caught up")
assert s.task_mode == linuxcnc.MODE_MDI, s.task_mode
c.mode(linuxcnc.MODE_MANUAL)
c.wait_complete()
turn(["joint.0"])
wait(lambda: abs(position() - start - 1) < 1e-6, "wheel works once on")
c.home(-1)
wait(lambda: s.homed[0] and s.homed[1], "homing once on")

# The axis wheel, which only works homed, and a drive that stops being ready.
c.teleop_enable(1)
c.wait_complete()
c.jog(linuxcnc.JOG_CONTINUOUS, False, 0, 10)
wait(lambda: get("joint.0.vel-cmd") > 9, "jog")
messages()
pin("motion.drives-ready", 0)
wait(off, "off when no longer ready")
assert get("joint.0.vel-cmd") == 0
expect_message("drives no longer ready")
state(linuxcnc.STATE_ON)
wait(lambda: turning_on() and amps(), "turning on homed")
c.teleop_enable(1)
wait(lambda: s.motion_mode == linuxcnc.TRAJ_MODE_TELEOP, "axis mode while turning on")
start = position()
turn(["axis.x"])
hold(lambda: turning_on() and position() == start, "axis wheel while turning on")

# Machine Off and E-stop cancel, and a late ready changes nothing.
state(linuxcnc.STATE_OFF)
wait(off, "Machine Off while turning on")
state(linuxcnc.STATE_ON)
wait(lambda: turning_on() and amps(), "turning on again")
state(linuxcnc.STATE_ESTOP)
wait(off, "E-stop while turning on")
pin("motion.drives-ready", 1)
hold(off, "late ready after E-stop")
state(linuxcnc.STATE_ESTOP_RESET)
hold(off, "still off after reset")

# The E-stop chain opening outside task cancels it as well.
pin("motion.drives-ready", 0)
state(linuxcnc.STATE_ON)
wait(lambda: turning_on() and amps(), "turning on before external E-stop")
hal.disconnect("iocontrol.0.emc-enable-in")
pin("iocontrol.0.emc-enable-in", 0)
wait(lambda: off() and s.task_state == linuxcnc.STATE_ESTOP, "external E-stop while turning on")
pin("iocontrol.0.emc-enable-in", 1)
state(linuxcnc.STATE_ESTOP_RESET)

# Never ready: off after the timeout, which a repeated On does not extend.
pin("motion.power-up-timeout", 0.5)
messages()
begin = time.monotonic()
state(linuxcnc.STATE_ON)
hold(turning_on, "before the timeout", 0.3)
state(linuxcnc.STATE_ON)
wait(off, "off after the timeout")
assert 0.45 < time.monotonic() - begin < 0.7, time.monotonic() - begin
expect_message("drives not ready")
pin("motion.drives-ready", 1)
hold(off, "late ready after the timeout")

# Drives without a ready output: a fixed time, even past the timeout.
pin("motion.power-up-time", 0.8)
begin = time.monotonic()
state(linuxcnc.STATE_ON)
hold(turning_on, "before the fixed time", 0.6)
wait(on, "on after the fixed time")
assert 0.75 < time.monotonic() - begin < 1.0, time.monotonic() - begin
c.teleop_enable(1)
wait(lambda: s.motion_mode == linuxcnc.TRAJ_MODE_TELEOP, "axis mode")
start = position()
turn(["axis.x"])
wait(lambda: abs(position() - start - 1) < 1e-6, "axis wheel works once on")
state(linuxcnc.STATE_OFF)
wait(off, "off at the end")
pin("motion.power-up-time", 0)

# A spindle the machine acquires first is part of turning on.
ack_spindle = False
state(linuxcnc.STATE_ON)
wait(lambda: s.powering_up, "acquiring the spindle")
assert not amps()
hold(lambda: s.powering_up and not on(), "waiting for the spindle")
wait(off, "spindle not acquired")

print("drive power-up ok", flush=True)
