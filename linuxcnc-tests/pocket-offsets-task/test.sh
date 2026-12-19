#!/bin/bash

cp -f tool.tbl.original tool.tbl
rm -f sim.var

# the lathe of the tool wear tests, with the change handshake left to
# test-ui.py, and offsets for pockets 1 to 3 of 4
../tool-wear-common/make-ini.sh lathe.ini \
    halfile=../tool-wear-abort/core_sim_handshake.hal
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
exec linuxcnc -r lathe.ini
