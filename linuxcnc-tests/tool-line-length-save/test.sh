#!/bin/bash
set -e
python3 make-table.py > tool.tbl
rm -f sim.var
../tool-wear-common/make-ini.sh lathe.ini
linuxcnc -r lathe.ini

# a random toolchanger: M6 cannot save the table and fails
python3 make-table.py random > tool.tbl
rm -f sim.var
../tool-wear-common/make-ini.sh random.ini ui=./random-ui.py random=1
linuxcnc -r random.ini

# a save that cannot complete leaves the table file as it was; a table
# reached through a symbolic link stays a link
chmod -R u+w table 2>/dev/null || true
rm -rf table
mkdir table
echo "T1 P1 X+5.000000 Z+10.000000 WX+0.200000 WZ-0.100000 Q3 ;front tool" > table/real.tbl
ln -s real.tbl table/tool.tbl
rm -f sim.var
../tool-wear-common/make-ini.sh readonly.ini ui=./readonly-dir-ui.py
sed -i 's#^TOOL_TABLE = tool.tbl$#TOOL_TABLE = table/tool.tbl#' readonly.ini
linuxcnc -r readonly.ini
