#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Print the touch controller of a Redmi Note 4 MTK (nikel) running stock MIUI, over adb.
# The fitted one is the I2C device that has a driver bound.
adb "$@" shell 'd=/sys/bus/i2c/devices
[ -e $d/4-0038/driver ] && echo "FocalTech FT5346"
[ -e $d/4-004a/driver ] && echo "Atmel maXTouch"
[ -e $d/4-005d/driver ] && echo "Goodix GT915L"'
