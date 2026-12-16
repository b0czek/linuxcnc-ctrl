#!/bin/bash
# Without [EMCIO]TOOL_DATABASE task saves the tool table file.
set -e
python3 make-table.py > tool.tbl
rm -f sim.var
../tool-wear-common/make-ini.sh lathe.ini
sed -i '/^TOOL_DATABASE = /d' lathe.ini
linuxcnc -r lathe.ini

# a save that cannot complete leaves the table file as it was; a table
# reached through a symbolic link stays a link
chmod -R u+w table 2>/dev/null || true
rm -rf table
mkdir table
echo "T1 P1 X+5.000000 Z+10.000000 WX+0.200000 WZ-0.100000 Q3 ;front tool" > table/real.tbl
ln -s real.tbl table/tool.tbl
rm -f sim.var
../tool-wear-common/make-ini.sh readonly.ini ui=./readonly-dir-ui.py
sed -i -e '/^TOOL_DATABASE = /d' \
    -e 's#^TOOL_TABLE = tool.tbl$#TOOL_TABLE = table/tool.tbl#' readonly.ini
linuxcnc -r readonly.ini
