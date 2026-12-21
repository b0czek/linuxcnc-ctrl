#!/usr/bin/env python3
"""Moving a tool to a pocket number another tool has, or to pocket 0: a
nonrandom changer keeps both tools in the shared pocket and takes pocket 0 as
"no pocket", a random changer refuses both updates."""

import subprocess
import sys

sys.path.insert(0, "../tool-table-load")
from common import *

ini = linuxcnc.ini(sys.argv[sys.argv.index("-ini") + 1])
random = int(ini.find("EMCIO", "RANDOM_TOOLCHANGER")) == 1


def update(toolno, pocket):
    return subprocess.run(["./tool-cmd", linuxcnc.nmlfile, "update",
                           str(toolno), str(pocket)], timeout=30).returncode


start()
if random:
    print("*** a random changer refuses T1 into T2's pocket")
    before = table()
    if update(1, 2) != 1:
        fail("the update did not fail")
    wait_error("can't update tool 1: another tool has that pocket")
    if table() != before:
        fail("the table file was rewritten:\n" + table())
    print("*** and refuses pocket 0, its spindle")
    if update(2, 0) != 1:
        fail("the update did not fail")
    wait_error("can't update tool 2: pocket 0 is the spindle")
    if table() != before:
        fail("the table file was rewritten:\n" + table())
else:
    print("*** a nonrandom changer puts T1 in T2's pocket")
    if update(1, 2) != 0:
        fail("the update did not succeed")
    wait_for(lambda: "T1 P2 Z+1.000000" in saved()
             and "T2 P2 Z+2.000000" in saved(), "both tools saved in P2")
    print("*** and loads it")
    mdi("M61 Q1")
    wait_for(lambda: spindle_tool_is(1), "T1 in the spindle")
    print("*** a nonrandom changer takes T2 out of its pocket with pocket 0")
    if update(2, 0) != 0:
        fail("the update did not succeed")
    wait_for(lambda: "T2 P0 Z+2.000000" in saved(), "T2 saved in P0")
    print("*** and changes to it")
    mdi("T2 M6")
    wait_for(lambda: spindle_tool_is(2), "T2 in the spindle")
    if "T2 P0 Z+2.000000" not in saved():
        fail("T2 lost pocket 0 in the change:\n" + table())
print(table())
print("*** all checks passed")
sys.exit(0)
