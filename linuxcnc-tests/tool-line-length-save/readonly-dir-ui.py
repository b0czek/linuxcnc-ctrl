#!/usr/bin/env python3
"""The tool table is replaced whole, through a file written next to it. If
that file cannot be made (here: the directory is not writable), the save
fails, the table file is left as it was and the edit is not kept. A table
named through a symbolic link is written to the file the link names, and
the link stays."""

import linuxcnc
import linuxcnc_util

import math
import os
import sys
import time

c = linuxcnc.command()
e = linuxcnc.error_channel()
s = linuxcnc.stat()
l = linuxcnc_util.LinuxCNC(command=c, status=s, error=e)

DIR = "table"
LINK = os.path.join(DIR, "tool.tbl")
REAL = os.path.join(DIR, "real.tbl")


def fail(msg):
    os.chmod(DIR, 0o755)
    print("ERROR: " + msg)
    sys.exit(1)


def check(what, got, expected):
    print("%s = %.6f (expecting %.6f)" % (what, got, expected))
    if math.fabs(got - expected) > 1e-6:
        fail("%s = %f, expected %f" % (what, got, expected))


def wxoffset():
    s.poll()
    return [t for t in s.tool_table[1:] if t.id == 1][0].wxoffset


def table():
    with open(REAL) as f:
        return f.read()


def wait_error(text, timeout=10):
    start = time.time()
    while time.time() - start < timeout:
        err = e.poll()
        if err is None:
            time.sleep(0.01)
            continue
        print("(error channel: %s)" % (err[1],))
        if err[0] in (linuxcnc.OPERATOR_ERROR, linuxcnc.NML_ERROR) and text in err[1]:
            return
    fail("no error containing '%s'" % text)


l.wait_for_linuxcnc_startup()
c.state(linuxcnc.STATE_ESTOP_RESET)
c.state(linuxcnc.STATE_ON)
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()

before = table()
os.chmod(DIR, 0o555)
if os.access(DIR, os.W_OK):
    # root writes anyway: the failure cannot be made here
    print("*** directory still writable (root?), refused save not checked")
else:
    print("*** a save that cannot write its file is refused, file kept")
    c.mdi("g10 l3 p1 x0.1")
    if c.wait_complete() != linuxcnc.RCS_ERROR:
        fail("G10 with a failed save did not fail")
    wait_error("offsets not stored")
    if table() != before:
        fail("the table file changed:\n" + table())
    check("T1 wxoffset after the failed save", wxoffset(), 0.2)
os.chmod(DIR, 0o755)
if sorted(os.listdir(DIR)) != ["real.tbl", "tool.tbl"]:
    fail("files left in %s: %s" % (DIR, os.listdir(DIR)))

print("*** a save through the symbolic link replaces the file it names")
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()
c.mdi("g10 l3 p1 x0.1")
c.wait_complete()
start = time.time()
while "WX+0.100000" not in table():
    if time.time() - start > 10:
        fail("the edit was not saved:\n" + table())
    time.sleep(0.01)
if not os.path.islink(LINK) or os.readlink(LINK) != "real.tbl":
    fail("%s is no longer a link to real.tbl" % LINK)
check("T1 wxoffset after the save", wxoffset(), 0.1)
if sorted(os.listdir(DIR)) != ["real.tbl", "tool.tbl"]:
    fail("files left in %s: %s" % (DIR, os.listdir(DIR)))
print("*** all checks passed")
sys.exit(0)
