#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Finger-detect experiments on the GF3208.
fpfdt.py base [N]      sample the detect base N times (empty sensor)
fpfdt.py arm SECONDS   sample a base, arm finger-down detection, watch GPIO86 and status 0x126
fpfdt.py sleep|idle    send the sleep or idle command and read the chip ID back"""
import fcntl
import os
import struct
import sys
import time

sys.path.insert(0, "/root")  # where fpcap.py was copied on the phone
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from fpcap import Chip

# finger-down mode block, registers 0x020..0x22a (values read from the stock trustlet)
DOWN = bytes.fromhex("4010200100141200000000000000000024085c400500000000010000000000000000000000000000000000000000000005010000010028080048ff440100000000000000000000000000000000000000000056781234ffffffff0000000000000401157f817f8c7f977fb07f867f8c7fa07fb37f847f887fa07fb87f000000000000000000000000000000000000000000000000000000000000000100000000000000000000000000000007000000000002000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000100000000000039000000000000000000000000000000000000000000000000048200ffffff00000000000000000000006400000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000002b19291800000000000000000000000000530080000000000000000000000000039808050000000000000000")


def block_write(c, reg, data):
    n = len(data) // 2
    c.xfer(bytes([0xf0, reg >> 8, reg & 0xff, n >> 8, n & 0xff]) + data)


def base(c):
    c.cmd(0xc0)
    time.sleep(0.001)
    block_write(c, 0x20, DOWN)
    c.write(0x120, 0x0400)
    c.write(0x022, 0x2010)
    c.cmd(0xc1)
    time.sleep(0.001)
    c.cmd(0xa1)
    time.sleep(0.006)
    c.cmd(0xc0)
    time.sleep(0.001)
    return struct.unpack(">12H", c.read(0xa2, 24))


def arm(c, raw, delta=None):
    b = bytearray(DOWN)
    for i, w in enumerate(raw):
        b[0x84 - 0x20 + 2 * i] = (w >> 1) & 0xff
    if delta is not None:
        b[0x82 - 0x20] = delta
    c.cmd(0xc0)
    time.sleep(0.001)
    block_write(c, 0x20, bytes(b))
    c.cmd(0xc1)


def gpio_in(line):
    chip = open("/dev/gpiochip0", "rb")
    cfg = struct.pack("QI5I", 4, 0, 0, 0, 0, 0, 0).ljust(272, b"\0")     # input
    req = bytearray(struct.pack("64I", line, *([0] * 63)) + b"fpfdt".ljust(32, b"\0") + cfg +
                    struct.pack("II5Ii", 1, 0, 0, 0, 0, 0, 0, 0))
    fcntl.ioctl(chip, 0xc250b407, req)
    return struct.unpack_from("i", req, len(req) - 4)[0]


def level(fd):
    v = bytearray(struct.pack("QQ", 0, 1))
    fcntl.ioctl(fd, 0xc010b40e, v)
    return struct.unpack("QQ", v)[0] & 1


def main():
    c = Chip("/dev/spidev0.0", 8000000)
    what = sys.argv[1]
    if what in ("sleep", "idle"):
        c.cmd(0xc8 if what == "sleep" else 0xc0)
        time.sleep(0.01)
        print("chip id after %s: %08x" % (what, c.chip_id()))
        return
    c.enable()
    if what == "base":
        for _ in range(int(sys.argv[2]) if len(sys.argv) > 2 else 3):
            raw = base(c)
            print(" ".join("%04x" % w for w in raw), " bases", " ".join("%02x" % ((w >> 1) & 0xff) for w in raw))
            time.sleep(0.2)
        return
    secs = float(sys.argv[2])
    delta = int(sys.argv[3], 0) if len(sys.argv) > 3 else None
    irq = gpio_in(86)
    raw = base(c)
    print("base", " ".join("%04x" % w for w in raw))
    arm(c, raw, delta)
    t0 = time.monotonic()
    last = None
    while time.monotonic() - t0 < secs:
        lv = level(irq)
        if lv != last:
            print("%7.3f irq line %d" % (time.monotonic() - t0, lv))
            last = lv
            if lv:
                st = c.read16(0x126)
                now = struct.unpack(">12H", c.read(0xa2, 24))
                print("        status %04x  areas %s" % (st, " ".join("%04x" % w for w in now)))
                c.write(0x124, st)
                print("        after ack: status %04x, line %d" % (c.read16(0x126), level(irq)))
                if st & 0x100 and not st & 0x82:
                    continue
                time.sleep(1.0)
                raw = base(c)
                arm(c, raw, delta)
                print("        re-armed, base", " ".join("%04x" % w for w in raw))
                last = None
        time.sleep(0.005)
    print("end: status %04x line %d" % (c.read16(0x126), level(irq)))
    c.cmd(0xc0)


main()
