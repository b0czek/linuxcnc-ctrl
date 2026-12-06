#!/usr/bin/env python3
"""Spindle position and index reference in linuxcnc.stat (see README).

reference: availability-controlled spindle.
estop: uncontrolled spindle.
noencoder: uncontrolled spindle, spindle.0.index-enable not connected."""
import sys
import time

import hal
import linuxcnc

MODE = next(m for m in ("reference", "estop", "noencoder")
            if m in sys.argv)
c, s, e = linuxcnc.command(), linuxcnc.stat(), linuxcnc.error_channel()


def fail(message):
    s.poll()
    print("FAIL (%s): %s; spindle=%r Z=%.4f errors=%r" %
          (MODE, message, s.spindle[0], s.position[2], drain()))
    sys.exit(1)


def drain():
    errors = []
    while True:
        error = e.poll()
        if error is None:
            return errors
        errors.append(error[1])


def check(condition, message):
    if not condition:
        fail(message)


def wait(predicate, label, timeout=10.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        s.poll()
        if predicate():
            return
        time.sleep(0.002)
    fail("timeout: " + label)


def done():
    check(c.wait_complete(10) == linuxcnc.RCS_DONE, "command failed")
    s.poll()


def spindle():
    s.poll()
    return s.spindle[0]


def referenced():
    return spindle()["homed"]


def index_enable():
    return bool(hal.get_value("spindle.0.index-enable"))


def mdi(code):
    c.mdi(code)
    done()


def machine_on():
    c.state(linuxcnc.STATE_ESTOP_RESET)
    done()
    c.state(linuxcnc.STATE_ON)
    done()
    wait(lambda: s.spindle[0]["available"], "spindle available")
    c.mode(linuxcnc.MODE_MDI)
    done()


def run_without_index_enable(seconds):
    """Watch spindle.0.index-enable stay false while the spindle runs."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        check(not index_enable(), "index-enable armed")
        time.sleep(0.001)


def spindle_stop():
    mdi("M5")

    def still():
        position = spindle()["position"]
        time.sleep(0.05)
        return position == spindle()["position"]
    wait(still, "spindle stopped")


def g33_from_index(code="G33 Z-2 K0.5", angle=0.0):
    """G33 from Z0: Z must start moving the start angle (revolutions) after
    an index pulse, where spindle.revs restarts from 0."""
    mdi("G0 X0 Z0")
    c.mdi(code)
    start_revs = None
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        s.poll()
        if start_revs is None and s.position[2] < -0.001:
            start_revs = s.spindle[0]["position"]
        if start_revs is not None and abs(s.position[2] + 2) < 1e-6:
            break
        time.sleep(0.0005)
    done()
    check(start_revs is not None and angle <= start_revs < angle + 0.3,
          "G33 started at spindle position %r" % start_revs)
    check(abs(s.position[2] + 2) < 1e-6, "G33 did not reach Z-2")


wait(lambda: s.task_state == linuxcnc.STATE_ESTOP, "startup")
check(isinstance(spindle()["position"], float), "no spindle position")
check(not referenced(), "referenced at startup")
machine_on()
check(not referenced() and not index_enable(), "referenced after Machine On")

if MODE == "reference":
    # Reverse start arms the index; position counts down, unmodified.
    mdi("M4 S600")
    wait(referenced, "reference on spindle start")
    check(not index_enable(), "index-enable still armed")
    wait(lambda: spindle()["position"] < -3, "position counts down in M4")
    spindle_stop()
    # A referenced spindle is not armed again.
    mdi("M3 S600")
    run_without_index_enable(2.5)
    spindle_stop()
    check(referenced(), "reference lost on M5")
    away = spindle()["position"]
    check(away > 10, "spindle position %r" % away)

    # Availability release forgets it; the next start references again,
    # resetting spindle.revs at the index.
    c.set_spindle_availability(0, False)
    done()
    wait(lambda: s.spindle[0]["availability_state"] == 0, "spindle released")
    check(not referenced(), "referenced after release")
    c.set_spindle_availability(0, True)
    done()
    wait(lambda: s.spindle[0]["available"], "spindle acquired")
    check(not referenced(), "referenced after acquire")
    mdi("M3 S600")
    wait(referenced, "reference after reacquire")
    check(spindle()["position"] < 1.0,
          "position %r not reset at the index" % spindle()["position"])
    spindle_stop()

    # A G33 with a start angle while the start's own arm is pending: the
    # planner shares the index pulse and still starts D past it.
    c.set_spindle_availability(0, False)
    done()
    wait(lambda: s.spindle[0]["availability_state"] == 0, "spindle released")
    c.set_spindle_availability(0, True)
    done()
    wait(lambda: s.spindle[0]["available"], "spindle acquired")
    check(not referenced(), "referenced after reacquire")
    g33_from_index("M3 S600 G33 Z-2 K0.5 D90", 0.25)
    check(referenced(), "not referenced after G33")
    spindle_stop()
elif MODE == "estop":
    # Spindle off and orient drop an arm still waiting for its index (the
    # slow spindle needs up to 30 s per revolution).
    mdi("M3 S2")
    wait(index_enable, "slow start arms index-enable")
    mdi("M5")
    wait(lambda: not index_enable(), "M5 drops the arm")
    mdi("M3 S2")
    wait(index_enable, "slow start arms index-enable again")
    c.mdi("M19 R0")
    wait(lambda: not index_enable(), "M19 drops the arm")
    hal.set_p("spindle.0.is-oriented", "1")
    done()
    hal.set_p("spindle.0.is-oriented", "0")
    check(not referenced(), "referenced without an index")
    mdi("M3 S600")
    wait(referenced, "reference on spindle start")
    spindle_stop()
    # Machine Off keeps it; E-stop forgets it.
    c.state(linuxcnc.STATE_OFF)
    done()
    time.sleep(0.2)
    check(referenced(), "Machine Off cleared the reference")
    c.state(linuxcnc.STATE_ON)
    done()
    c.state(linuxcnc.STATE_ESTOP)
    done()
    wait(lambda: not s.spindle[0]["homed"], "E-stop clears")
    # E-stop also drops an arm still waiting for its index.
    machine_on()
    mdi("M3 S2")
    wait(index_enable, "slow start arms index-enable")
    check(not referenced(), "referenced before an index")
    c.state(linuxcnc.STATE_ESTOP)
    done()
    wait(lambda: not index_enable(), "E-stop drops the pending arm")
    time.sleep(0.5)
    check(not referenced(), "referenced after E-stop")
else:
    # Nothing clears the arm: the spindle stays unreferenced, and spindle
    # moves other than position-synchronized ones still run.
    mdi("M3 S600")
    wait(index_enable, "spindle start arms index-enable")
    mdi("G1 X1 Z-1 F100")
    mdi("G95 G1 Z-2 F0.1")
    mdi("G94")
    check(abs(s.position[2] + 2) < 1e-6, "feed moves did not finish")
    spindle_stop()
    mdi("M4 S300")
    run_spindle = spindle()["position"]
    time.sleep(0.3)
    check(spindle()["position"] < run_spindle, "position did not count down")
    check(not referenced() and index_enable(), "arm changed without an index")
    spindle_stop()
    c.state(linuxcnc.STATE_ESTOP)
    done()
    wait(lambda: not index_enable(), "E-stop drops the arm")
    check(not referenced(), "referenced after E-stop")

errors = [m for m in drain() if "lead-in" not in m]
check(not errors, "unexpected errors")
print("spindle index reference %s ok" % MODE)
