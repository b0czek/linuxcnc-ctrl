#!/bin/bash

cp -f tool.tbl.original tool.tbl
rm -f tool.db tool.db-wal tool.db-shm
rm -f sim.var

../tool-wear-common/make-ini.sh lathe.ini halfile=core_sim_handshake.hal
exec linuxcnc -r lathe.ini
