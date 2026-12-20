#!/bin/bash
set -e
# RIP layout: $HEADERS is $TOPDIR/include; the NML headers are not installed
TOPDIR=$(dirname "$HEADERS")
g++ -I"$HEADERS" -I"$TOPDIR/src" -I"$TOPDIR/src/emc" \
    -I"$TOPDIR/src/emc/nml_intf" -I"$TOPDIR/src/libnml" \
    ../tool-crud-refusal/tool-cmd.cc -L"$LIBDIR" -Wl,-rpath,"$LIBDIR" \
    -lnml -llinuxcnc -o tool-cmd

# the lathe of the tool wear tests, with the change handshake left to
# test-ui.py, and offsets for pockets 1 to 3 of 4
make_ini() {
    ../tool-wear-common/make-ini.sh lathe.ini "$@"
    sed -i '/^\[EMCIO\]$/a POCKETS = 4' lathe.ini
    cat >> lathe.ini <<'INI'

[POCKET_1]
X_OFFSET = 10
Z_OFFSET = -30

[POCKET_2]
X_OFFSET = -15
Z_OFFSET = 40

[POCKET_3]
Z_OFFSET = 7.5
INI
}

cp -f tool.tbl.original tool.tbl
rm -f sim.var
make_ini halfile=../tool-wear-abort/core_sim_handshake.hal
linuxcnc -r lathe.ini

# a pocket past POCKETS: the table does not load, nor is such a pocket given
printf 'T1 P1\nT5 P5 ;past pocket 4\n' > tool.tbl
rm -f sim.var
make_ini ui=./pocket-past-ui.py
linuxcnc -r lathe.ini
