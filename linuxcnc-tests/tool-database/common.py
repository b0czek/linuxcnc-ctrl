# shared by the *-ui.py programs
import linuxcnc
import linuxcnc_util

import math
import os
import sqlite3
import sys
import time

c = linuxcnc.command()
e = linuxcnc.error_channel()
s = linuxcnc.stat()
l = linuxcnc_util.LinuxCNC(command=c, status=s, error=e)

DATABASE = "tool.db"


def fail(msg):
    print("ERROR: " + msg)
    sys.exit(1)


def check(what, got, expected):
    print("%s = %r (expecting %r)" % (what, got, expected))
    if isinstance(expected, float):
        ok = math.fabs(got - expected) < 1e-6
    else:
        ok = got == expected
    if not ok:
        fail("%s = %r, expected %r" % (what, got, expected))


def start():
    l.wait_for_linuxcnc_startup()
    c.state(linuxcnc.STATE_ESTOP_RESET)
    c.state(linuxcnc.STATE_ON)
    c.mode(linuxcnc.MODE_MDI)
    c.wait_complete()


def mdi(cmd):
    print("mdi: " + cmd)
    c.mdi(cmd)
    result = c.wait_complete(10)
    if result == -1:
        fail("timeout running '%s'" % cmd)
    s.poll()
    return result


def messages(kinds, timeout=2.0):
    """What the error channel says within `timeout`, of the given kinds."""
    found = []
    end = time.time() + timeout
    while time.time() < end:
        msg = e.poll()
        if msg is None:
            time.sleep(0.01)
            continue
        print("(error channel: %s)" % (msg[1],))
        if msg[0] in kinds:
            found.append(msg[1])
    return found


def wait_message(kinds, text, timeout=10.0):
    end = time.time() + timeout
    while time.time() < end:
        msg = e.poll()
        if msg is None:
            time.sleep(0.01)
            continue
        print("(error channel: %s)" % (msg[1],))
        if msg[0] in kinds and text in msg[1]:
            return
    fail("no message containing '%s'" % text)


ERRORS = (linuxcnc.OPERATOR_ERROR, linuxcnc.NML_ERROR)
TEXT = (linuxcnc.OPERATOR_TEXT, linuxcnc.NML_TEXT)


def tools():
    """The tools task publishes, without the spindle's entry."""
    s.poll()
    return {t.id: t for t in s.tool_table[1:] if t.id >= 0}


def stored(sql, args=()):
    """Rows of the tool database, read as another process may: read-only."""
    db = sqlite3.connect("file:%s?mode=ro" % DATABASE, uri=True)
    try:
        return db.execute(sql, args).fetchall()
    finally:
        db.close()


def stored_z(toolno):
    rows = stored("SELECT offset_z FROM tools WHERE tool_no = ?", (toolno,))
    return rows[0][0] if rows else None
