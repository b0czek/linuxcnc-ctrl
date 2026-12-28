#!/bin/sh
set -e

linuxcnc -r test.ini
sed '/\[TRAJ\]/a PLANNER_TYPE = 1\nMAX_LINEAR_JERK = 10000' test.ini > scurve.ini
linuxcnc -r scurve.ini
