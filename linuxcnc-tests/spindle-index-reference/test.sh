#!/bin/sh
set -e
linuxcnc -r reference.ini
linuxcnc -r estop.ini
linuxcnc -r noencoder.ini
