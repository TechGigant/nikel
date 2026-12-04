#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Identify the fingerprint sensor on SPI1 (/dev/spidev1.0, module spidev): try the ID read of
the FPC1020 family and of Goodix's GF3xxx "Milan" family. Read-only towards the chip apart from
the address phase of each read.  fpid.py [/dev/spidevX.Y]"""
import array
import ctypes
import fcntl
import sys

DEV = sys.argv[1] if len(sys.argv) > 1 else "/dev/spidev1.0"


class Xfer(ctypes.Structure):
    _fields_ = [("tx_buf", ctypes.c_uint64), ("rx_buf", ctypes.c_uint64), ("len", ctypes.c_uint32),
                ("speed_hz", ctypes.c_uint32), ("delay_usecs", ctypes.c_uint16),
                ("bits_per_word", ctypes.c_uint8), ("cs_change", ctypes.c_uint8),
                ("tx_nbits", ctypes.c_uint8), ("rx_nbits", ctypes.c_uint8),
                ("word_delay_usecs", ctypes.c_uint8), ("pad", ctypes.c_uint8)]


def xfer(fd, tx, speed=1000000):
    t = (ctypes.c_uint8 * len(tx))(*tx)
    r = (ctypes.c_uint8 * len(tx))()
    x = Xfer(ctypes.addressof(t), ctypes.addressof(r), len(tx), speed, 0, 8, 0, 0, 0, 0, 0)
    fcntl.ioctl(fd, 0x40206b00, x)          # SPI_IOC_MESSAGE(1)
    return bytes(r)


fd = open(DEV, "r+b", buffering=0)
fcntl.ioctl(fd, 0x40016b01, array.array("B", [0]))      # SPI_IOC_WR_MODE 0
print("FPC1020 family, HWID register 0xfc:", xfer(fd, [0xfc, 0, 0]).hex(" "))
print("FPC status 0x14, interrupt 0x18:   ", xfer(fd, [0x14, 0]).hex(" "), "/", xfer(fd, [0x18, 0]).hex(" "))
for addr in (0x0000, 0x0142, 0x0184):
    xfer(fd, [0xf0, addr >> 8, addr & 0xff])
    print("Goodix read at 0x%04x:             " % addr, xfer(fd, [0xf1] + [0] * 8).hex(" "))
