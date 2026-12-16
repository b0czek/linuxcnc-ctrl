#!/bin/bash
# Usage: make-ini.sh OUTPUT [ui=PROGRAM] [halfile=FILE]
set -e
output=$1
shift
ui=./test-ui.py halfile=LIB:core_sim.hal
for setting in "$@"; do
    case "$setting" in
        ui=*) ui=${setting#ui=} ;;
        halfile=*) halfile=${setting#halfile=} ;;
        *) echo "make-ini.sh: unknown setting $setting" >&2; exit 2 ;;
    esac
done
sed -e "s#^DISPLAY = ./test-ui.py\$#DISPLAY = $ui#" \
    -e "s#^HALFILE = LIB:core_sim.hal\$#HALFILE = $halfile#" \
    "$(dirname "$0")/lathe.ini.in" > "$output"
