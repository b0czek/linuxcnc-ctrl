#!/usr/bin/env python3
from common import *

l.wait_for_linuxcnc_startup()
print("*** an import that would lose a line creates no database")
wait_message(ERRORS, "tool.tbl line 2: tool line longer than 510 characters refused")
wait_message(ERRORS, "tool database tool.db not created: tool table tool.tbl "
             "has lines that cannot be imported")
check("published tools", sorted(tools()), [])
if os.path.exists(DATABASE):
    fail("tool.db was created")
start()
print("*** nothing can be stored")
c.mdi("g10 l1 p1 z5")
c.wait_complete()
wait_message(ERRORS, "tool 1 not found in the tool table")

print("*** a load_tool_table that fails again leaves the machine running")
mdi("m3 s100")
c.load_tool_table()
c.wait_complete()
wait_message(ERRORS, "tool database tool.db not created")
s.poll()
check("spindle direction after the refusal", s.spindle[0]["direction"], 1)
check("task state after the refusal", s.task_state, linuxcnc.STATE_ON)
mdi("m5")

print("*** with the line corrected, load_tool_table imports the file")
with open("tool.tbl", "w") as f:
    f.write("T1 P1 Z+1.000000\nT2 P2 Z+2.000000 D0.5\n")
c.load_tool_table()
c.wait_complete()
wait_message(TEXT, "tool table tool.tbl imported into tool database tool.db: 2 tools")
check("published tools", sorted(tools()), [1, 2])
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()
mdi("g10 l1 p1 z5")
check("stored T1 Z", stored_z(1), 5.0)
print("*** all checks passed")
sys.exit(0)
