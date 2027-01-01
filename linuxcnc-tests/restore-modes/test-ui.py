#!/usr/bin/env python3

import os
import sys
import time

import hal
import linuxcnc

command = linuxcnc.command()
status = linuxcnc.stat()
errors = linuxcnc.error_channel()
failures = []
current = ""

UNITS, PLANE, DISTANCE, IJK, DIAMETER = (200, 210), (170, 180, 190), \
    (900, 910), (901, 911), (70, 80)
FEED_MODE, SPINDLE_MODE = (930, 940, 950), (960, 970)
PATH, RETRACT = (610, 611, 640), (980, 990)
SYSTEM = (540, 550, 560, 570, 580, 590, 591, 592, 593)
GROUPS = (UNITS, PLANE, DISTANCE, IJK, DIAMETER, FEED_MODE, SPINDLE_MODE,
          PATH, RETRACT, SYSTEM)

# What an operator of a lathe has set, as far as possible from the program's
LATHE = ("G21 G18 G90 G90.1 G7", "G99", "G57", "G64 P0.05 Q0.02",
         "G95 F0.25", "G96 D1500 S120")
PROGRAM = """G20 G17 G91 G91.1
G8 G98 G55
G61
G94 F30
G97 S500
"""


def fail(message):
    failures.append("%s: %s" % (current, message))
    print("FAIL %s: %s" % (current, message), flush=True)


def check(actual, expected, what):
    if isinstance(expected, float):
        same = abs(actual - expected) < 1e-6
    else:
        same = actual == expected
    if not same:
        fail("%s is %r, expected %r" % (what, actual, expected))


def wait(condition, what, timeout=10.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        status.poll()
        if condition():
            return True
        time.sleep(0.002)
    fail("timeout waiting until %s" % what)
    return False


def idle():
    return status.interp_state == linuxcnc.INTERP_IDLE and \
        status.exec_state == linuxcnc.EXEC_DONE and status.queue == 0


def settle():
    """Idle, with the commands queued by the end of the program issued."""
    wait(idle, "idle")
    command.wait_complete(5)
    time.sleep(0.05)
    wait(idle, "idle")


def mdi(*lines):
    command.mode(linuxcnc.MODE_MDI)
    command.wait_complete(5)
    for line in lines:
        command.mdi(line)
        if command.wait_complete(10) != linuxcnc.RCS_DONE:
            fail("MDI %s did not complete" % line)
    status.poll()


def debug_value(expression):
    while errors.poll():
        pass
    mdi("(debug,%s)" % expression)
    deadline = time.time() + 2
    while time.time() < deadline:
        message = errors.poll()
        if message:
            return message[1].strip()
        time.sleep(0.005)
    return None


def modes():
    status.poll()
    result = {}
    for group in GROUPS:
        result[str(group)] = [g for g in status.gcodes if g in group]
    result["F"] = round(status.settings[1], 6)
    result["S"] = round(status.settings[2], 6)
    result["P"] = round(status.settings[3], 6)
    result["Q"] = round(status.settings[4], 6)
    result["program_units"] = status.program_units
    result["g5x_index"] = status.g5x_index
    result["g5x_offset"] = [round(v, 6) for v in status.g5x_offset]
    result["rotation"] = round(status.rotation_xy, 6)
    for s in (0, 1):
        result["css_maximum %d" % s] = status.spindle[s]["css_maximum"]
    return result


def check_modes(before, ignore=()):
    after = modes()
    for key in before:
        if key not in ignore and after[key] != before[key]:
            fail("%s is %s, was %s" % (key, after[key], before[key]))


def latch_reset():
    for n in (0, 1):
        hal.set_p("flipflop.%d.reset" % n, "1")
    time.sleep(0.01)
    for n in (0, 1):
        hal.set_p("flipflop.%d.reset" % n, "0")
    time.sleep(0.01)


def check_no_start():
    for n in (0, 1):
        check(hal.get_value("flipflop.%d.out" % n), False,
              "spindle %d started" % n)


def check_spindles_off():
    status.poll()
    for s in (0, 1):
        check(bool(status.spindle[s]["enabled"]), False, "spindle %d on" % s)
        check(status.spindle[s]["speed"], 0.0, "spindle %d speed" % s)
        check(hal.get_value("spindle.%d.speed-out" % s), 0.0,
              "spindle.%d.speed-out" % s)


def start(text, line=0):
    with open("program.ngc", "w") as f:
        f.write(text)
    command.mode(linuxcnc.MODE_AUTO)
    command.wait_complete(5)
    command.program_open("program.ngc")
    command.wait_complete(5)
    command.auto(linuxcnc.AUTO_RUN, line)


def moving(distance=0.2):
    """Wait until the program has made part of its slow X move."""
    status.poll()
    begin = status.actual_position[0]
    wait(lambda: abs(status.actual_position[0] - begin) > distance,
         "the program moves")


def prepare(*lines):
    """Known state: machine on, at a known place, the given modes set."""
    command.state(linuxcnc.STATE_ESTOP_RESET)
    command.state(linuxcnc.STATE_ON)
    command.wait_complete(5)
    mdi("M5 $-1", "M9", "G40 G49", "G92.1", "G21 G90 G94 G97 G8",
        "G97 $1", "G54", "G0 X10 Y10 Z10", "#<_hook> = 0",
        "#<_f_remap_runs> = 0", *(lines or LATHE))
    latch_reset()
    return modes()


def scenario(function):
    global current
    current = function.__name__
    print("scenario %s" % current, flush=True)
    while errors.poll():
        pass
    function()


def check_position_model():
    """The interpreter agrees with the restored system: X0 Y0 Z0 is there."""
    status.poll()
    offset, rotation = status.g5x_offset[:3], status.rotation_xy
    check(rotation, 0.0, "rotation")
    mdi("G90 G0 X0 Y0 Z0")
    for axis in range(3):
        check(status.position[axis], offset[axis] + status.g92_offset[axis]
              + status.tool_offset[axis], "position of axis %d" % axis)


def ends_normally():
    for end in ("M2\n", "M30\n", "%\n"):
        before = prepare()
        place = None
        start(("%\n" if end == "%\n" else "") + PROGRAM + "G1 X0.1\n" + end)
        settle()
        check_modes(before)
        place = list(status.position)
        check_no_start()
        check_spindles_off()
        time.sleep(0.05)
        status.poll()
        check(list(status.position), place, "place after the restore")
    check(debug_value("#<_feed>"), "0.250000", "#<_feed>")
    check_position_model()


def modes_only_program():
    before = prepare()
    start(PROGRAM + "M2\n")
    settle()
    check_modes(before)


def small_feed_and_inch():
    before = prepare("G20 G18 G95 F0.0013", "G97 S0.5", "G61.1", "G58")
    start("G21 G94 F200\nS900\nG64 P0.3\nG54\nG1 X12\nM2\n")
    settle()
    check_modes(before, ("P", "Q"))
    mdi("G21")


LONG = PROGRAM + "G1 X5\nG56 G64 P1 G93 G90 G18\n(read ahead)\nM66 P0 L0\nM2\n"


def abort():
    before = prepare()
    start(LONG)
    moving()
    command.abort()
    settle()
    check_modes(before)
    check_no_start()
    check_spindles_off()
    check_position_model()


def abort_without_reading_ahead_settling():
    """A mode change right behind Abort drops what the restore queued."""
    for mode in (linuxcnc.MODE_MANUAL, linuxcnc.MODE_MDI):
        before = prepare()
        start(LONG)
        moving()
        command.abort()
        command.mode(mode)
        settle()
        check_modes(before)
    check_position_model()


def estop_and_machine_off():
    for state in (linuxcnc.STATE_ESTOP, linuxcnc.STATE_OFF):
        before = prepare()
        start(LONG)
        moving()
        command.state(state)
        wait(lambda: status.task_state != linuxcnc.STATE_ON, "machine off")
        settle()
        check_modes(before)
        command.state(linuxcnc.STATE_ESTOP_RESET)
        command.state(linuxcnc.STATE_ON)
        settle()
        check_modes(before)
        check_no_start()
        check_position_model()


def external_estop():
    before = prepare()
    start(LONG)
    moving()
    hal.set_p("iocontrol.0.emc-enable-in", "0")
    wait(lambda: status.task_state == linuxcnc.STATE_ESTOP, "E-stop")
    settle()
    hal.set_p("iocontrol.0.emc-enable-in", "1")
    check_modes(before)
    command.state(linuxcnc.STATE_ESTOP_RESET)
    command.state(linuxcnc.STATE_ON)
    settle()
    check_modes(before)
    check_position_model()


def interpreter_error():
    before = prepare()
    start(PROGRAM + "G1 X0.1\nG1 X0.1 Y[1/0]\nM2\n")
    settle()
    check_modes(before)
    check_no_start()
    check_position_model()


def motion_error():
    before = prepare()
    start(PROGRAM + "G1 X0.1\nG4 P0.1\nG0 X100\nM2\n")
    settle()
    check_modes(before)
    check_position_model()


def abort_with_spindle_on():
    before = prepare()
    start(PROGRAM + "M3 S700\nM4 $1 S300\nG1 X5\nM2\n")
    moving()
    status.poll()
    check(hal.get_value("spindle.0.on"), True, "the program's spindle on")
    command.abort()
    settle()
    latch_reset()
    check_modes(before)
    check_spindles_off()
    mdi("G55", "S130", "G57")
    check_spindles_off()
    check_no_start()
    # the limit is in force again, not only shown
    mdi("G8", "G0 X0", "M3")
    check(hal.get_value("spindle.0.speed-out"), 1500.0, "limited speed")
    mdi("M5")


def error_leaves_spindle_alone():
    before = prepare()
    start(PROGRAM + "M3 S700\nG1 X0.1\nY[1/0]\nM2\n")
    settle()
    check(hal.get_value("spindle.0.on"), True, "the error stops no spindle")
    check(hal.get_value("spindle.0.speed-out"), 700.0, "its speed")
    check_modes(before, ("S", "css_maximum 0", str(SPINDLE_MODE)))
    check(status.settings[2], 700.0, "S of the running spindle")
    mdi("M5")


def css_spindle_left_on_keeps_surface_speed():
    prepare("G21 G97 S100")
    start("%\nG20 G96 D900 S100\nM3\nG0 X1\n%\n")
    settle()
    speed = hal.get_value("spindle.0.speed-out")
    check(speed > 0, True, "spindle left on by %")
    check(round(status.settings[2], 6), 30.48, "S in m/min")
    check(status.spindle[0]["css_maximum"], 900.0, "its limit")
    mdi("M5", "G97")


def second_spindle():
    before = prepare("G21 G8 G90 G54", "G96 $1 D2222 S80", "G95 $1 F0.3")
    start("G94 F100\nG97 $1\nS50 $1\nG96 D99 S10\nG1 X12\nM2\n")
    settle()
    check_modes(before)
    mdi("G0 X0", "M3 $1")
    check(hal.get_value("spindle.1.speed-out"), 2222.0, "limit of spindle 1")
    mdi("M5 $1")


def second_abort_and_mode_changes_restore_nothing():
    prepare()
    start(LONG)
    moving()
    command.abort()
    settle()
    mdi("G91 G17", "G8 G94 F77", "G55", "G97 S20", "G64 P0.3 Q0.1")
    chosen = modes()
    command.mode(linuxcnc.MODE_AUTO)
    command.wait_complete(5)
    command.abort()
    settle()
    command.mode(linuxcnc.MODE_MANUAL)
    command.wait_complete(5)
    command.state(linuxcnc.STATE_OFF)
    command.state(linuxcnc.STATE_ON)
    settle()
    check_modes(chosen)
    mdi("G90")


def hook_has_the_last_word():
    before = prepare()
    mdi("#<_hook> = 1")
    start(LONG)
    moving()
    command.abort()
    settle()
    check(status.g5x_index, 6, "system set by ON_ABORT_COMMAND")
    check_modes(before, ("g5x_index", "g5x_offset", str(SYSTEM)))
    command.mode(linuxcnc.MODE_MDI)
    mdi("#<_hook> = 0")


def restore_runs_no_remap():
    before = prepare()
    mdi("#<_f_remap_runs> = 0")
    start("G94 F300\nG1 X11\nM2\n")
    settle()
    check_modes(before)
    check(debug_value("#<_f_remap_runs>"), "1.000000", "runs of the F remap")


def abort_in_sub_and_remap():
    for text in ("o<s1> sub\nG91\nG1 X1\nG1 X5\no<s1> endsub\n" + PROGRAM +
                 "o<s1> call\nM2\n",
                 PROGRAM + "M410\nM2\n"):
        before = prepare()
        start(text)
        moving()
        command.abort()
        settle()
        check_modes(before)
        check_position_model()


def single_step():
    before = prepare()
    with open("program.ngc", "w") as f:
        f.write(PROGRAM + "G1 X0.1\nG1 X0.1\nM2\n")
    command.mode(linuxcnc.MODE_AUTO)
    command.wait_complete(5)
    command.program_open("program.ngc")
    command.wait_complete(5)
    saw_program = False
    for _ in range(40):
        command.auto(linuxcnc.AUTO_STEP)
        time.sleep(0.15)
        status.poll()
        saw_program |= status.g5x_index == 2
        if status.interp_state == linuxcnc.INTERP_IDLE:
            break
    check(saw_program, True, "program's own modes while stepping")
    settle()
    check_modes(before)


def pause_and_resume():
    before = prepare()
    start(PROGRAM + "G1 X0.05\nG1 X0.05\nM2\n")
    moving(0.1)
    for _ in range(2):
        command.auto(linuxcnc.AUTO_PAUSE)
        time.sleep(0.1)
        status.poll()
        check(status.paused, True, "paused")
        check(status.g5x_index, 2, "system while paused")
        command.auto(linuxcnc.AUTO_RESUME)
        time.sleep(0.05)
    settle()
    check_modes(before)
    # once more, aborted while paused
    start(LONG)
    moving()
    command.auto(linuxcnc.AUTO_PAUSE)
    time.sleep(0.1)
    command.abort()
    settle()
    check_modes(before)


def run_from_line():
    before = prepare()
    start(PROGRAM + "G90 G21 F2000\nG1 X3\nG1 X4\nM2\n", 7)
    settle()
    check_modes(before)
    start(PROGRAM + "G90 G21 F2000\nG1 X3\nF20 G1 X9\nM2\n", 8)
    moving()
    command.abort()
    settle()
    check_modes(before)
    check_position_model()


def texts_of_errors():
    texts = []
    while True:
        message = errors.poll()
        if not message:
            return texts
        texts.append(message[1].strip())


def feed_on_the_last_line():
    before = prepare("G21 G8 G94 F100")
    start("G1 X11\nM2 F100\n")
    settle()
    check_modes(before)


def refused_feed(line):
    """A G95 feed while the spindle is released: one error, no motion."""
    status.poll()
    place = list(status.position)
    command.mdi(line)
    check(command.wait_complete(5), linuxcnc.RCS_ERROR, "result of " + line)
    settle()
    time.sleep(0.2)
    texts = texts_of_errors()
    check(len(texts), 1, "errors %s" % texts)
    check(all("unavailable spindle 0" in text for text in texts), True,
          "reason in %s" % texts)
    status.poll()
    check(list(status.position), place, "place after " + line)


def synchronized_feed(line, distance, spindle=0):
    begin = hal.get_value("integ.%d.out" % spindle)
    mdi(line)
    turned = hal.get_value("integ.%d.out" % spindle) - begin
    needed = distance / 0.5
    # a little more to start, stop and see it finish
    check(needed <= turned < needed + 3, True,
          "%s in %.2f revolutions, not %.2f" % (line, turned, needed))


def released_spindle():
    """G95 and G96 come back while the program has released the spindle."""
    for spindle_mode, rest in (("G97 S600", "M2\n"),
                               ("G96 D1500 S120", "G1 X13 F60\nM2\n")):
        mdi("M54 $0")
        before = prepare("G21 G90 G8", "G95 F0.5", spindle_mode)
        texts_of_errors()
        start("G94 F600\nM55 $0\nG1 X11\n" + rest)
        if "X13" in rest:
            moving(1.2)
            command.abort()
        settle()
        time.sleep(0.3)
        check(texts_of_errors(), [], "errors after the program")
        check_modes(before)
        mdi("G0 X12")
        check(texts_of_errors(), [], "errors of a rapid move")
        refused_feed("G1 X13")
        refused_feed("G2 X13 Y11 I1 J0")
        check_modes(before)
        # back again, each feed follows the spindle
        mdi("M54 $0", "M3")
        check(hal.get_value("spindle.0.speed-out"),
              600.0 if "G97" in spindle_mode else 1500.0, "speed")
        synchronized_feed("G1 X15", 3)
        mdi("G0 X12")
        synchronized_feed("G1 X14", 2)
        check(texts_of_errors(), [], "errors with the spindle back")
        mdi("M5")


def held_feed(line):
    """A G95 feed while its spindle stands: it waits and does not creep."""
    status.poll()
    place = list(status.position)
    command.mdi(line)
    time.sleep(0.4)
    status.poll()
    moved = max(abs(a - b) for a, b in zip(status.position, place))
    check(moved < 0.001, True, "%s with the spindle off moved %f" %
          (line, moved))
    command.abort()
    settle()
    status.poll()
    return status.position[0]


def g95_follows_its_own_spindle():
    """G96 and G97 lines name another spindle than G95 does."""
    for lines, other, own in (
            (("G95 $0 F0.5", "G97 S600", "G97 $1 S300"), 1, 0),
            (("G95 $1 F0.5", "G97 $1 S600", "G97 S300"), 0, 1)):
        for program in ("G94 F600\nG1 X11\nM2\n",
                        "G94 F60\nG1 X15\nM2\n"):
            before = prepare("G21 G90 G8", *lines)
            start(program)
            if "F60\n" in program:
                moving()
                command.abort()
            settle()
            check_modes(before)
            mdi("M3 $%d S300" % other, "G0 X10")
            held_feed("G1 X13")
            mdi("G0 X10", "M3 $%d S600" % own)
            synchronized_feed("G1 X13", 3, own)
            mdi("M5 $-1")


def g95_survives_what_stops_motion():
    """An abort, E-stop or machine off clears motion's synchronization."""
    def off():
        command.state(linuxcnc.STATE_OFF)
        wait(lambda: status.task_state != linuxcnc.STATE_ON, "machine off")

    def estop():
        hal.set_p("iocontrol.0.emc-enable-in", "0")
        wait(lambda: status.task_state == linuxcnc.STATE_ESTOP, "E-stop")
        hal.set_p("iocontrol.0.emc-enable-in", "1")
        command.state(linuxcnc.STATE_ESTOP_RESET)

    def abort_feed():
        mdi("M3")
        command.mdi("G1 X40")
        moving()
        command.abort()

    for stop in (off, estop, abort_feed):
        before = prepare("G21 G90 G8", "G95 F0.5", "G97 S600")
        start("G1 X10\nM2\n")
        settle()
        stop()
        settle()
        command.state(linuxcnc.STATE_ON)
        settle()
        check_modes(before)
        mdi("M5")
        place = held_feed("G1 X30")
        held_feed("G2 X30 Y10 I%f J0" % ((30 - place) / 2))
        mdi("G0 X10", "M3")
        synchronized_feed("G1 X13", 3)
        mdi("M5")


def g95_after_threading():
    """G33 and G76 have the spindle to themselves; G95 goes on after them."""
    prepare("G21 G18 G90 G8", "G95 F0.5", "G97 S600", "G0 X10 Z0")
    mdi("M3")
    for thread in ("G33 Z-4 K2", "G76 P1 Z-4 I-1 J0.3 K0.6 R1"):
        mdi("G0 X10 Z0", thread)
        synchronized_feed("G1 Z-7", 7 + status.position[2])
    mdi("M5")


def many_aborts():
    """Aborts in quick succession while the axes still slow down."""
    hal.set_p("ini.x.max_acceleration", "200")
    hal.set_p("ini.0.max_acceleration", "200")
    time.sleep(0.1)
    before = prepare("G21 G90 G8", "G57", "G95 F0.5", "G97 S600")
    start("G54 G94 F12000\nG1 X290\nM2\n")
    moving(100)
    for _ in range(15):
        command.abort()
        time.sleep(0.03)
    settle()
    check_modes(before)
    held_feed("G91 G1 X-3")
    mdi("G90")
    hal.set_p("ini.x.max_acceleration", "5000")
    hal.set_p("ini.0.max_acceleration", "5000")
    time.sleep(0.1)


def many_aborts_while_releasing():
    """Aborts while M55 waits for the spindle's answer."""
    mdi("M54 $0")
    before = prepare("G21 G90 G8", "G57", "G95 F0.5", "G97 S600")
    texts_of_errors()
    hal.set_p("or2.0.in1", "1")
    start("G54 G94 F600\nG1 X11\nM55 $0\nG1 X12\nM2\n")
    wait(lambda: not hal.get_value("spindle.0.availability-request"),
         "release asked for")
    for _ in range(15):
        command.abort()
        time.sleep(0.03)
    hal.set_p("or2.0.in1", "0")
    settle()
    time.sleep(0.3)
    check(len(texts_of_errors()) <= 1, True, "no flood of errors")
    check_modes(before)
    mdi("M54 $0", "G0 X10", "M3")
    synchronized_feed("G1 X13", 3)
    mdi("M5")


def estop_with_released_spindle():
    mdi("M54 $0")
    before = prepare("G21 G90 G8", "G95 F0.5", "G97 S600")
    texts_of_errors()
    start("G94 F60\nM55 $0\nG1 X15\nM2\n")
    moving()
    hal.set_p("iocontrol.0.emc-enable-in", "0")
    wait(lambda: status.task_state == linuxcnc.STATE_ESTOP, "E-stop")
    command.mode(linuxcnc.MODE_MANUAL)
    settle()
    time.sleep(0.3)
    check(texts_of_errors(), [], "errors after E-stop")
    hal.set_p("iocontrol.0.emc-enable-in", "1")
    command.state(linuxcnc.STATE_ESTOP_RESET)
    command.state(linuxcnc.STATE_ON)
    settle()
    check_modes(before)
    mdi("M54 $0", "G0 X10", "M3")
    synchronized_feed("G1 X13", 3)
    check(texts_of_errors(), [], "errors with the spindle back")


def g92():
    # the operator's offset, with no other G92 in the program
    prepare("G54", "G0 X0 Y0 Z0", "G92 X1 Y2", "G21 G8 G94 F100")
    offset = list(status.g92_offset)
    check(offset[:3], [-1.0, -2.0, 0.0], "G92 offset")
    start("G55\nG91\nF60\nG1 X5\nM2\n")
    moving()
    command.abort()
    settle()
    check(list(status.g92_offset), offset, "G92 offset after the abort")
    check_position_model()
    # none before the program and one only read ahead: none after
    prepare("G54", "G21 G8 G94 F100")
    start("G91 F60\nG1 X5\nG92 X50\nG1 X3\nM2\n")
    moving()
    command.abort()
    settle()
    check(list(status.g92_offset), [0.0] * 9, "G92 offset")
    check_position_model()
    # an executed one is the program's to leave, as before
    prepare("G54", "G21 G8 G94 F100", "G0 X10")
    start("G56\nG92 X0\nM2\n")
    settle()
    check(status.g5x_index, 1, "system")
    check(status.g92_offset[0], 5.0, "G92 set by the program")
    check_position_model()


def tool_offset_stays():
    prepare()
    start("T1 M6\nG43\nG20 G55\nM2\n")
    settle()
    check(status.tool_offset[2], 5.0, "tool offset")
    check_position_model()
    mdi("G49")


def comp_ends_off():
    for end in ("G1 X10 F30\n", "Y[1/0]\n"):
        before = prepare("G21 G17 G90 G8 G94 F500", "G58")
        start("G54 G20\nG41.1 D0.1\nG1 X1 F30\nX2\nX3\n" + end + "M2\n")
        if "/" not in end:
            moving()
            command.abort()
        settle()
        check_modes(before)
        check(400 in status.gcodes, True, "G40")
        check_position_model()


def m70_to_m73():
    before = prepare("G21 G17 G90 G8 G94 F100", "G54")
    # M72 without M70 in the program is an error, as it always was
    start("G91\nM72\nM2\n")
    settle()
    texts = texts_of_errors()
    check(any("missing M70/M73" in text for text in texts), True,
          "error for M72 without M70")
    check_modes(before)
    start("""o<auto> sub
M73
G91 G20 F5
o<auto> endsub
G95 F0.04
M70
G94 G91 F500
M72
(debug,main #<_feed> #<_incremental>)
o<auto> call
(debug,sub #<_feed> #<_incremental> #<_metric>)
M2
""")
    settle()
    texts = texts_of_errors()
    check("main 0.040000 0.000000" in texts, True, "M70/M72 in %s" % texts)
    check("sub 0.040000 0.000000 1.000000" in texts, True,
          "M73 in %s" % texts)
    check_modes(before)


wait(lambda: status.linear_units != 0 and status.task_state != 0, "start")
hal_component = hal.component("restore-modes-test")
hal_component.ready()
command.state(linuxcnc.STATE_ESTOP_RESET)
command.state(linuxcnc.STATE_ON)
command.home(-1)
wait(lambda: all(status.homed[:3]), "homed")
mdi("G10 L2 P1 X0 Y0 Z0 R0", "G10 L2 P2 X2 Y3 Z4 R30",
    "G10 L2 P3 X5 Y6 Z7 R0", "G10 L2 P4 X8 Y9 Z10 R0",
    "G10 L2 P5 X11 Y12 Z13 R0", "G10 L2 P6 X1 Y1 Z1 R0")

GROUP_SCENARIOS = {
    "end": [
        ends_normally, modes_only_program, small_feed_and_inch,
        css_spindle_left_on_keeps_surface_speed, second_spindle,
        tool_offset_stays, m70_to_m73, feed_on_the_last_line],
    "abort": [
        abort, abort_without_reading_ahead_settling, estop_and_machine_off,
        external_estop, interpreter_error, motion_error,
        abort_with_spindle_on, error_leaves_spindle_alone, comp_ends_off],
    "control": [
        second_abort_and_mode_changes_restore_nothing,
        hook_has_the_last_word, abort_in_sub_and_remap, single_step,
        pause_and_resume, run_from_line, g92],
    "remap": [restore_runs_no_remap],
    "released": [released_spindle, many_aborts_while_releasing,
                 estop_with_released_spindle],
    "feed-per-rev": [
        g95_follows_its_own_spindle, g95_survives_what_stops_motion,
        g95_after_threading, many_aborts],
}
for function in GROUP_SCENARIOS[os.environ["RESTORE_MODES_GROUP"]]:
    scenario(function)

if current == "estop_with_released_spindle":
    mdi("M54 $0")
mdi("M5 $-1")
print("%d failures" % len(failures))
sys.exit(1 if failures else 0)
