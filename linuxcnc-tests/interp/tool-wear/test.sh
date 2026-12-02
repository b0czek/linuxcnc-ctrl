#!/bin/bash
rs274 -g test.ngc -t test.tbl | awk '{$1=""; print}' | sed 's/-0\.0000/0.0000/g'
result=${PIPESTATUS[0]}
if (( result != 0 )); then
    exit "$result"
fi

for invalid_program in invalid-*.ngc; do
    if rs274 -g "$invalid_program" -t test.tbl >/dev/null 2>&1; then
        echo "$invalid_program unexpectedly succeeded" >&2
        exit 1
    fi
done
