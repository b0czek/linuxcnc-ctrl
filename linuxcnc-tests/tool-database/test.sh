#!/bin/bash
set -e
reset() {
    rm -f sim.var tool.db tool.db-wal tool.db-shm
}

reset
cp -f tool.tbl.original tool.tbl
../tool-wear-common/make-ini.sh first.ini ui=./first-ui.py
linuxcnc -r first.ini
cmp tool.tbl tool.tbl.original || { echo "ERROR: tool.tbl was written"; exit 1; }

# a tool added to the file now is not imported
echo "T7 P7 Z+7.000000 ;added after the import" >> tool.tbl
../tool-wear-common/make-ini.sh second.ini ui=./second-ui.py
linuxcnc -r second.ini

# an import that would lose a line is refused
reset
python3 -c 'print("T1 P1 Z+1.000000\nT2 P2 Z+2.000000 D0." + "0" * 600)' > tool.tbl
../tool-wear-common/make-ini.sh refused-import.ini ui=./refused-import-ui.py
linuxcnc -r refused-import.ini

# configurations task refuses
for setting in "RANDOM_TOOLCHANGER = 1" "DB_PROGRAM = ./no-such-program"; do
    reset
    cp -f tool.tbl.original tool.tbl
    ../tool-wear-common/make-ini.sh refused.ini ui=./never-ui.py
    sed -i "/^\[EMCIO\]\$/a $setting" refused.ini
    if timeout 60 linuxcnc -r refused.ini > refused.log 2>&1; then
        echo "ERROR: LinuxCNC started with $setting"
        exit 1
    fi
    key=${setting%% *}
    grep -F "[EMCIO]$key is not supported" refused.log || {
        cat refused.log; echo "ERROR: no refusal for $setting"; exit 1; }
    [ ! -e tool.db ] || { echo "ERROR: $setting created tool.db"; exit 1; }
done
echo "*** all checks passed"
