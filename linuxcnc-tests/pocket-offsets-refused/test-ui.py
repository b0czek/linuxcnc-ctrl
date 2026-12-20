#!/usr/bin/env python3
"""Waits for LinuxCNC to start; it must not."""

import linuxcnc
import linuxcnc_util

l = linuxcnc_util.LinuxCNC(command=linuxcnc.command(),
                           status=linuxcnc.stat(),
                           error=linuxcnc.error_channel())
l.wait_for_linuxcnc_startup(timeout=5)
print("test-ui: started")
