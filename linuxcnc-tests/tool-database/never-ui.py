#!/usr/bin/env python3
# LinuxCNC must not get as far as starting the user interface.
import sys
print("ERROR: the user interface was started")
sys.exit(1)
