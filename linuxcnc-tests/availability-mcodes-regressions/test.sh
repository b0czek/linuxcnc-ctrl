#!/bin/sh
set -eu
python3 ../runtime-availability/make-fixtures.py
for scenario in ${AVAILABILITY_MCODE_REGRESSION_CASES:-sync step toolchange stopall}; do
    ini=test.ini
    case "$scenario" in
        toolchange|stopall) ini=released.ini ;;
    esac
    AVAILABILITY_REGRESSION_CASE=$scenario linuxcnc -r "$ini"
done
