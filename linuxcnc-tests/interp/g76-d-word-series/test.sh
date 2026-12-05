#!/bin/bash
# Only the spindle-sync calls, the CSS limit and the cutter radius matter here.
rs274 -g -t test.tbl d-word.ngc | awk '{$1=""; print}' |
    grep -E 'SPEED_FEED_SYNC\(|SET_SPINDLE_MODE\(0 [^0]|CUTTER_RADIUS_COMPENSATION\('
exit "${PIPESTATUS[0]}"
