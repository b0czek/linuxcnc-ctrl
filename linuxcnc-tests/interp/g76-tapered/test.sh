#!/bin/bash

rs274 -g test.ngc | awk '{$1=""; print}'
result=${PIPESTATUS[0]}
if (( result != 0 )); then
    exit "$result"
fi

for invalid_program in invalid-*.ngc; do
    if rs274 -g "$invalid_program" >/dev/null 2>&1; then
        echo "$invalid_program unexpectedly succeeded" >&2
        exit 1
    fi
done
