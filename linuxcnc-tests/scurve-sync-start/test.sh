#!/bin/bash
# See README. Ruckig failures are logged, not reported on the error channel.
set -o pipefail
log=$(mktemp)
trap 'rm -f "$log"' EXIT
linuxcnc -r test.ini 2>&1 | tee "$log"
if grep -Eq 'ruckig_plan_(position|velocity): invalid limits|Ruckig (velocity control )?planning failed' "$log"; then
    echo "the S-curve planner logged a Ruckig failure" >&2
    exit 1
fi
