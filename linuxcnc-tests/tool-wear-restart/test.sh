#!/bin/bash
set -e
cp -f tool.tbl.original tool.tbl
rm -f sim.var tool.db tool.db-wal tool.db-shm

# run 1: load T1, change its wear, shut down with it in the spindle
../tool-wear-common/make-ini.sh run1.ini ui=./run1.py
linuxcnc -r run1.ini
cmp tool.tbl tool.tbl.original

# run 2: the tool database has T1's stored wear; the spindle starts empty
../tool-wear-common/make-ini.sh run2.ini ui=./run2.py
linuxcnc -r run2.ini
