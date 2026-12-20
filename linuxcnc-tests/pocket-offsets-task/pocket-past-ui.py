#!/usr/bin/env python3
"""With pocket offsets for 4 pockets, a tool in pocket 5 would get no pocket
offset and cut off by one: a table holding one does not load, at startup or
on reload, and the tool update command refuses pocket 5."""

import subprocess
import sys

sys.path.insert(0, "../tool-table-load")
from common import *


def update(toolno, pocket):
    return subprocess.run(["./tool-cmd", linuxcnc.nmlfile, "update",
                           str(toolno), str(pocket)], timeout=30).returncode


start()
print("*** the table with T5 in pocket 5 does not load at startup")
wait_error("tool 5 has pocket 5, past [EMCIO]POCKETS = 4")
if tools():
    fail("tools loaded: %s" % sorted(tools()))

print("*** corrected, it loads")
with open("tool.tbl", "w") as f:
    f.write("T1 P1\nT5 P4\n")
c.load_tool_table()
c.wait_complete()
wait_for(lambda: sorted(tools()) == [1, 5], "T1 and T5 to load")

print("*** the update command refuses pocket 5")
before = table()
if update(5, 5) != 1:
    fail("the update to pocket 5 did not fail")
wait_error("can't update tool 5: pocket 5 is past [EMCIO]POCKETS = 4")
if table() != before:
    fail("the table file was rewritten:\n" + table())
if update(5, 3) != 0:
    fail("the update to pocket 3 did not succeed")
wait_for(lambda: "T5 P3" in saved(), "T5 saved in pocket 3")

print("*** a reload with a pocket past 4 keeps the table in use")
with open("tool.tbl", "w") as f:
    f.write("T1 P1\nT5 P7\n")
c.load_tool_table()
c.wait_complete()
wait_error("tool 5 has pocket 7, past [EMCIO]POCKETS = 4; the table in use is kept")
mdi_mode()
mdi("m61 q5")
wait_for(lambda: spindle_tool_is(5), "T5 in the spindle")
print("*** all checks passed")
sys.exit(0)
