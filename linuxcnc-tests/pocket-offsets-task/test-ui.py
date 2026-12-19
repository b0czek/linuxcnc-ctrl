#!/usr/bin/env python3
"""Pocket offsets through task, on a metric lathe with a fixed-pocket changer.

[POCKET_1] to [POCKET_3] give pockets 1 to 3 X (radius) and Z offsets. The
drills T1 and T2 have no offsets of their own; T3 has geometry and wear; T4
shares pocket 1 with T1. Applying a tool's offset adds its pocket's offset:
the tool table, #5401-#5409 and G10 keep each tool's own offset, while
stat.tool_offset, #5081-#5089 and the commanded position include the pocket.
stat.pocket_offset is the pocket part of stat.tool_offset.
"""

import linuxcnc
import hal

import math
import os
import sys
import time

sys.stdout = os.fdopen(sys.stdout.fileno(), 'w')

EPS = 1e-6
JOINT_EPS = 1e-3
TOOL_TABLE = "tool.tbl"
# X (radius), Z per pocket
POCKET = {0: (0.0, 0.0), 1: (10.0, -30.0), 2: (-15.0, 40.0), 3: (0.0, 7.5)}


def fail(msg):
    print("ERROR: " + msg)
    sys.exit(1)


def check(what, got, expected, eps=EPS):
    print("%s = %.6f (expecting %.6f)" % (what, got, expected))
    if math.fabs(got - expected) > eps:
        fail("%s = %f, expected %f" % (what, got, expected))


def wait_pin(name, value, timeout=5):
    start = time.time()
    while h[name] != value:
        if time.time() - start > timeout:
            fail("pin %s did not reach %s" % (name, value))
        time.sleep(0.01)


def wait_done(what, timeout=10):
    start = time.time()
    while time.time() - start < timeout:
        s.poll()
        if s.state == linuxcnc.RCS_DONE and \
           s.interp_state == linuxcnc.INTERP_IDLE:
            return
        time.sleep(0.01)
    fail("not idle after %s" % what)


def prepare_handshake():
    wait_pin('tool-prepare', 1)
    h['tool-prepared'] = 1
    wait_pin('tool-prepare', 0)
    h['tool-prepared'] = 0


def change_handshake():
    wait_pin('tool-change', 1)
    h['tool-changed'] = 1
    wait_pin('tool-change', 0)
    h['tool-changed'] = 0


def mdi(cmd):
    print("mdi: " + cmd)
    c.mode(linuxcnc.MODE_MDI)
    c.wait_complete()
    c.mdi(cmd)
    if c.wait_complete(10) == -1:
        fail("timeout running '%s'" % cmd)
    s.poll()


def change_tool(toolno):
    print("mdi: t%d m6" % toolno)
    c.mode(linuxcnc.MODE_MDI)
    c.wait_complete()
    c.mdi("t%d m6" % toolno)
    prepare_handshake()
    change_handshake()
    if c.wait_complete(10) == -1:
        fail("t%d m6 did not complete" % toolno)
    s.poll()
    check("tool_in_spindle", s.tool_in_spindle, toolno)


def param(n):
    c.mode(linuxcnc.MODE_MDI)
    c.wait_complete()
    c.mdi("(debug,#%d)" % n)
    c.wait_complete()
    start = time.time()
    while time.time() - start < 10:
        err = e.poll()
        if err is None:
            time.sleep(0.01)
            continue
        kind, text = err
        if kind == linuxcnc.OPERATOR_DISPLAY:
            return float(text)
        print(text)
    fail("no value for #%d" % n)


def drain_errors():
    while True:
        err = e.poll()
        if err is None:
            return
        print("(error channel: %s)" % (err[1],))


def check_applied(what, applied, pocket):
    """stat.tool_offset and #5081/#5083 are applied, stat.pocket_offset is
    pocket, and G0 X0 Z0 is commanded to applied in machine coordinates."""
    print("*** " + what)
    s.poll()
    check("stat.tool_offset X", s.tool_offset[0], applied[0])
    check("stat.tool_offset Z", s.tool_offset[2], applied[1])
    check("stat.pocket_offset X", s.pocket_offset[0], pocket[0])
    check("stat.pocket_offset Z", s.pocket_offset[2], pocket[1])
    for axis in (1, 3, 4, 5, 6, 7, 8):
        check("stat.pocket_offset[%d]" % axis, s.pocket_offset[axis], 0.0)
    check("#5081 applied X", param(5081), applied[0])
    check("#5083 applied Z", param(5083), applied[1])
    mdi("g0 x0 z0")
    start = time.time()
    while not s.inpos:
        if time.time() - start > 10:
            fail("not in position after G0 X0 Z0")
        time.sleep(0.01)
        s.poll()
    check("commanded machine X", s.position[0], applied[0])
    check("commanded machine Z", s.position[2], applied[1])
    # motion can end a move a fraction of a micron from the commanded
    # position; a wrong pocket offset is millimetres off
    check("joint 0 (X) position", s.joint_position[0], applied[0], JOINT_EPS)
    check("joint 2 (Z) position", s.joint_position[2], applied[1], JOINT_EPS)


def check_own(toolno, x, z):
    """The tool table, as status and as the file, holds the tool's own
    offset."""
    s.poll()
    entry = [t for t in s.tool_table[1:] if t.id == toolno]
    if len(entry) != 1:
        fail("tool %d not in stat.tool_table" % toolno)
    check("stat.tool_table T%d xoffset" % toolno, entry[0].xoffset, x)
    check("stat.tool_table T%d zoffset" % toolno, entry[0].zoffset, z)
    with open(TOOL_TABLE) as f:
        line = [l for l in f if l.split() and l.split()[0] == "T%d" % toolno]
    if len(line) != 1:
        fail("T%d not in %s" % (toolno, TOOL_TABLE))
    print("%s: %s" % (TOOL_TABLE, line[0].strip()))
    values = {}
    for token in line[0].split(";")[0].split()[1:]:
        letters = token.rstrip("+-.0123456789")
        values[letters] = float(token[len(letters):])
    check("%s T%d P" % (TOOL_TABLE, toolno), values["P"],
          {1: 1, 2: 2, 3: 3, 4: 1}[toolno])
    check("%s T%d X" % (TOOL_TABLE, toolno), values.get("X", 0.0), x)
    check("%s T%d Z" % (TOOL_TABLE, toolno), values.get("Z", 0.0), z)


h = hal.component("python-ui")
h.newpin("tool-prepare", hal.Type.BOOL, hal.Dir.IN)
h.newpin("tool-prepared", hal.Type.BOOL, hal.Dir.OUT)
h.newpin("tool-change", hal.Type.BOOL, hal.Dir.IN)
h.newpin("tool-changed", hal.Type.BOOL, hal.Dir.OUT)
h.ready()
os.system("halcmd source ./postgui.hal")

c = linuxcnc.command()
s = linuxcnc.stat()
e = linuxcnc.error_channel()

c.state(linuxcnc.STATE_ESTOP_RESET)
c.state(linuxcnc.STATE_ON)
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()

print("*** the drills' own offsets are zero")
check_own(1, 0.0, 0.0)
check_own(2, 0.0, 0.0)
check_applied("nothing loaded", (0.0, 0.0), POCKET[0])

change_tool(1)
check_applied("T1 M6: pocket 1", POCKET[1], POCKET[1])
check("#5401 T1 own X", param(5401), 0.0)
check("#5403 T1 own Z", param(5403), 0.0)
check_own(1, 0.0, 0.0)
print("*** pocket X is a radius: G7 X40 is radius 20 from the pocket")
mdi("g7 g0 x40 z0")
check("commanded machine X in G7", s.position[0], 20.0 + POCKET[1][0])
mdi("g8")

change_tool(2)
check_applied("T2 M6: pocket 2", POCKET[2], POCKET[2])

change_tool(3)
check_applied("T3 M6: own geometry and wear plus pocket 3",
              (-2.0, 5.0 + 0.1 + 7.5), POCKET[3])
check("#5401 T3 own X", param(5401), -2.0)
check("#5403 T3 own Z", param(5403), 5.0)

mdi("g43 h2")
check_applied("G43 H2 with T3 loaded: T2's pocket", POCKET[2], POCKET[2])
mdi("g43.1 z1")
check_applied("G43.1 Z1: Z as given, X keeps pocket 2",
              (POCKET[2][0], 1.0), (POCKET[2][0], 0.0))
mdi("g43.2 h3")
check_applied("G43.2 H3 adds T3's own geometry and wear only",
              (POCKET[2][0] - 2.0, 1.0 + 5.1), (POCKET[2][0], 0.0))
mdi("g49")
check_applied("G49", (0.0, 0.0), (0.0, 0.0))

mdi("m61 q4")
check_applied("M61 Q4: own X1 plus the shared pocket 1",
              (1.0 + POCKET[1][0], POCKET[1][1]), POCKET[1])

print("*** touch off T1 at machine X30 Z20")
mdi("m61 q1")
mdi("g0 x20 z50")
check("commanded machine X", s.position[0], 30.0)
check("commanded machine Z", s.position[2], 20.0)
mdi("g10 l10 p1 x25 z45")
# the whole offset is X30-25 = 5, Z20-45 = -25; T1 keeps it less pocket 1
check_own(1, 5.0 - POCKET[1][0], -25.0 - POCKET[1][1])
check("#5401 T1 own X after G10 L10", param(5401), 5.0 - POCKET[1][0])
check("#5403 T1 own Z after G10 L10", param(5403), -25.0 - POCKET[1][1])
mdi("g43")
s.poll()
check("program X after G43", s.position[0] - s.tool_offset[0], 25.0)
check("program Z after G43", s.position[2] - s.tool_offset[2], 45.0)
check_applied("G43 after G10 L10", (5.0, -25.0), POCKET[1])

mdi("g53 g0 x30 z20")
mdi("g10 l11 p2 x0 z0")
# G59.3 is zero: the whole offset is machine X30 Z20, less pocket 2
check_own(2, 30.0 - POCKET[2][0], 20.0 - POCKET[2][1])

print("*** abort while the change to T2 is pending: T1 and pocket 1 stay")
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()
c.mdi("t2 m6")
prepare_handshake()
wait_pin('tool-change', 1)
c.abort()
wait_pin('tool-change', 0)
wait_done("abort during change")
drain_errors()
s.poll()
check("tool_in_spindle", s.tool_in_spindle, 1)
check_applied("after the aborted change", (5.0, -25.0), POCKET[1])
# The interpreter read ahead to T2 and pocket 2; after the abort its copy of
# the pocket part is T1's again, which G43.1 keeps on X
mdi("g43.1 z1")
check_applied("G43.1 Z1 after the aborted change: X keeps pocket 1",
              (5.0, 1.0), (POCKET[1][0], 0.0))

print("*** a unit change keeps the interpreter's pocket part in step")
# G20 runs before G43.1 in the block: pocket 1's X stays 10 mm, not 10 inch
mdi("g20 g43.1 z1")
check_applied("G20 G43.1 Z1: Z is one inch, X keeps pocket 1",
              (5.0, 25.4), (POCKET[1][0], 0.0))
mdi("g21 g43.1 z1")
check_applied("G21 G43.1 Z1: back to mm", (5.0, 1.0), (POCKET[1][0], 0.0))
mdi("g43")

print("*** all checks passed")
sys.exit(0)
