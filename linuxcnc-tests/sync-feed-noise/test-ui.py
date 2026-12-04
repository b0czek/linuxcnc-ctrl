#!/usr/bin/env python3
"""Run feed-per-revolution moves against a noisy spindle feedback and
require them to finish (issue #177: the S-curve planner stalled them)."""
import os
import sys
import tempfile
import time
import linuxcnc

c, s, errors = linuxcnc.command(), linuxcnc.stat(), linuxcnc.error_channel()

PROGRAMS = {
    'g97': 'G97 S500 M3',
    'g96': 'G96 D500 S250 M3',
    'g64p': 'G97 S500 M3 G64 P0.01',
}
BODY = """G21 G18 G90 G7 G40 G54 G95
{spindle}
G0 X54 Z-48
G1 X48 Z-50.5 F{feed}
G1 X48 Z-60
G1 X52 Z-60
G0 X54 Z3
M5
M30
"""


def done():
    assert c.wait_complete(10) == linuxcnc.RCS_DONE, errors.poll()


def wait(predicate, label, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        s.poll()
        if predicate():
            return
        time.sleep(.01)
    raise AssertionError((label, s.current_vel, s.distance_to_go,
                          s.motion_line, errors.poll()))


c.state(linuxcnc.STATE_ESTOP_RESET); done()
c.state(linuxcnc.STATE_ON); done()
c.mode(linuxcnc.MODE_MANUAL); done()
c.home(-1); done()
wait(lambda: all(s.homed[:2]), 'homing', 10)

feed = os.environ.get('SYNC_FEED', '0.08')
program_dir = tempfile.mkdtemp(prefix='sync-feed-noise-')
for name, spindle in PROGRAMS.items():
    path = os.path.join(program_dir, name + '.ngc')
    with open(path, 'w') as program:
        program.write(BODY.format(spindle=spindle, feed=feed))
    c.mode(linuxcnc.MODE_AUTO); done()
    c.program_open(path); done()
    c.auto(linuxcnc.AUTO_RUN, 0)
    wait(lambda: s.interp_state != linuxcnc.INTERP_IDLE, name + ' start', 5)
    wait(lambda: s.interp_state == linuxcnc.INTERP_IDLE, name + ' finish', 60)
    message = errors.poll()
    assert message is None, (name, message)
    print(name, 'finished', flush=True)

print('sync feed noise ok', flush=True)
c.state(linuxcnc.STATE_OFF); done()
sys.exit(0)
