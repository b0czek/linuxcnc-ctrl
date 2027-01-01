#!/bin/bash
# Runs one group of test-ui.py's scenarios in the calling test's directory.
# Usage: run-group.sh GROUP [INI line for the [RS274NGC] section]
set -e
rm -f sim.var sim.var.bak
cp -f ../tool.tbl.original tool.tbl
sed "s/^# GROUP_SETTING\$/$2/" ../test.ini.in > test.ini
export RESTORE_MODES_GROUP=$1
exec linuxcnc -r test.ini
