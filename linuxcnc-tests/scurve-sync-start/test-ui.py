#!/usr/bin/env python3
"""Run spindle-synchronized moves with the S-curve planner (PLANNER_TYPE = 1);
test.sh rejects any Ruckig failure the planner logs while they run."""
import sys
import time

import linuxcnc

c, s = linuxcnc.command(), linuxcnc.stat()


def wait(predicate, label, timeout=30.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        s.poll()
        if predicate():
            return
        time.sleep(0.01)
    print("timeout: %s X=%.4f Z=%.4f" % (label, s.position[0], s.position[2]))
    sys.exit(1)


wait(lambda: s.task_state == linuxcnc.STATE_ESTOP, "LinuxCNC did not initialize")
c.state(linuxcnc.STATE_ESTOP_RESET)
c.state(linuxcnc.STATE_ON)
c.mode(linuxcnc.MODE_AUTO)
c.wait_complete()
c.program_open("test.ngc")
c.wait_complete()
c.auto(linuxcnc.AUTO_RUN, 0)
wait(lambda: s.interp_state != linuxcnc.INTERP_IDLE, "program did not start")
wait(lambda: s.interp_state == linuxcnc.INTERP_IDLE and s.queue == 0,
     "program did not finish")
if abs(s.position[0] - 10.0) > 0.001 or abs(s.position[2]) > 0.001:
    print("program ended at X=%.4f Z=%.4f" % (s.position[0], s.position[2]))
    sys.exit(1)
print("scurve sync start ok")
