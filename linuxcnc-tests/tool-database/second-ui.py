#!/usr/bin/env python3
from common import *

l.wait_for_linuxcnc_startup()
print("*** a restart reads the database; the changed file is not imported")
check("import messages", messages(TEXT + ERRORS), [])
check("published tools", sorted(tools()), [1, 2])
check("published T2 Z", tools()[2].zoffset, 23.0)
s.poll()
check("tool in spindle", s.tool_in_spindle, 0)
print("*** all checks passed")
sys.exit(0)
