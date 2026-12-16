#!/usr/bin/env python3
from common import *

l.wait_for_linuxcnc_startup()
print("*** the first start imports tool.tbl")
wait_message(TEXT, "tool table tool.tbl imported into tool database tool.db: "
             "2 tools, T0 left out, no pockets")
check("published tools", sorted(tools()), [1, 2])
check("stored tools", stored("SELECT tool_no, pocket_no FROM tools ORDER BY tool_no"),
      [(1, None), (2, None)])
t1 = tools()[1]
check("T1 pocket", t1.pocketno, 0)
check("T1 zoffset", t1.zoffset, 10.0)
check("T1 wxoffset", t1.wxoffset, 0.2)
check("T1 wzoffset", t1.wzoffset, -0.1)
check("T1 orientation", t1.orientation, 3)
check("stored T1 comment", stored("SELECT comment FROM tools WHERE tool_no = 1"),
      [("front tool",)])
check("T2 diameter", tools()[2].diameter, 0.8)
start()

print("*** a G10 is stored, then published")
mdi("g10 l1 p2 z21")
check("published T2 Z", tools()[2].zoffset, 21.0)
check("stored T2 Z", stored_z(2), 21.0)

print("*** with the database locked a G10 fails and changes nothing")
lock = sqlite3.connect(DATABASE, isolation_level=None)
lock.execute("BEGIN IMMEDIATE")
result = mdi("g10 l1 p2 z22")
if result != linuxcnc.RCS_ERROR:
    fail("G10 with the database locked finished with %d" % result)
wait_message(ERRORS, "tool 2: offsets not stored, tool table unchanged")
lock.execute("ROLLBACK")
lock.close()
check("published T2 Z after the failed commit", tools()[2].zoffset, 21.0)
check("T2 Z the interpreter reads", s.toolinfo(2)["zoffset"], 21.0)
check("stored T2 Z after the failed commit", stored_z(2), 21.0)
c.mode(linuxcnc.MODE_MDI)
c.wait_complete()
mdi("g10 l1 p2 z23")
check("stored T2 Z once unlocked", stored_z(2), 23.0)

print("*** M61 records the loaded tool")
mdi("m61 q1")
l.wait_for_tool_in_spindle(1)
check("stored loaded tool",
      stored("SELECT tools.tool_no FROM spindle JOIN tools USING (tool_id)"),
      [(1,)])

print("*** load_tool_table reads the database again")
c.load_tool_table()
if c.wait_complete(10) != linuxcnc.RCS_DONE:
    fail("load_tool_table did not finish")
check("published T2 Z after the reload", tools()[2].zoffset, 23.0)
check("errors after the reload", messages(ERRORS), [])
print("*** all checks passed")
sys.exit(0)
