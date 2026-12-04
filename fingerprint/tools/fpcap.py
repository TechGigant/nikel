#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Capture raw frames from the Goodix GF3208 fingerprint sensor (chip ID 0x2202) through spidev.
Register recipe: goodix-gxfp3200-linux docs/PROTOCOL.md (same die on a laptop). Needs
spidev bufsiz >= 16384.  fpcap.py [-d /dev/spidev0.0] [-n frames] [-o prefix] [--otp]"""
import argparse
import array
import ctypes
import fcntl
import struct
import time

W, H = 108, 88
FRAME = 0x37b4


class Xfer(ctypes.Structure):
    _fields_ = [("tx_buf", ctypes.c_uint64), ("rx_buf", ctypes.c_uint64), ("len", ctypes.c_uint32),
                ("speed_hz", ctypes.c_uint32), ("delay_usecs", ctypes.c_uint16),
                ("bits_per_word", ctypes.c_uint8), ("cs_change", ctypes.c_uint8),
                ("tx_nbits", ctypes.c_uint8), ("rx_nbits", ctypes.c_uint8),
                ("word_delay_usecs", ctypes.c_uint8), ("pad", ctypes.c_uint8)]


class Chip:
    def __init__(self, dev, speed):
        self.fd = open(dev, "r+b", buffering=0)
        self.speed = speed
        fcntl.ioctl(self.fd, 0x40016b01, array.array("B", [0]))      # SPI_IOC_WR_MODE 0

    def xfer(self, tx):
        t = (ctypes.c_uint8 * len(tx)).from_buffer_copy(bytes(tx))
        r = (ctypes.c_uint8 * len(tx))()
        x = Xfer(ctypes.addressof(t), ctypes.addressof(r), len(tx), self.speed, 0, 8, 0, 0, 0, 0, 0)
        fcntl.ioctl(self.fd, 0x40206b00, x)                          # SPI_IOC_MESSAGE(1)
        return bytes(r)

    def cmd(self, c):
        self.xfer([c])

    def write(self, reg, val):
        self.xfer([0xf0, reg >> 8, reg & 0xff, 0, 1, val >> 8, val & 0xff])

    def read(self, reg, n):
        self.xfer([0xf0, reg >> 8, reg & 0xff])
        return self.xfer(bytes([0xf1]) + bytes(n))[1:]

    def read16(self, reg):
        return struct.unpack(">H", self.read(reg, 2))[0]

    def chip_id(self):
        b = self.read(0, 4)
        return b[2] << 24 | b[3] << 16 | b[0] << 8 | b[1]

    def otp(self):
        # 0x102 only ever takes 0x20/0x21/0x22: other values may program the OTP.
        out = bytearray()
        for i in range(32):
            self.write(0x102, 0x20)
            self.write(0x104, i >> 2)
            self.write(0x102, 0x21)
            self.write(0x102, 0x20)
            self.write(0x104, (i & 3) << 8)
            self.write(0x102, 0x22)
            self.write(0x102, 0x20)
            out.append(self.read16(0x106) & 0xff)
        return bytes(out)

    def enable(self):
        self.write(0x124, 0x0d00)
        self.write(0x204, 0x0000)
        self.cmd(0xc0)
        time.sleep(0.01)

    def capture(self, dac=0, timeout=0.5):
        self.cmd(0xc0)
        time.sleep(0.001)
        self.write(0x124, 0x00ff)
        self.write(0x05c, 0x0080)
        self.write(0x120, 0x0408)
        self.write(0x052, 0x0008)
        self.write(0x050, 0x0501)
        if dac:
            self.write(0x05c, dac)
        self.cmd(0xc2)
        time.sleep(0.001)
        self.write(0x054, 0x0110)
        end = time.monotonic() + timeout
        seen = []
        while time.monotonic() < end:
            v = self.read16(0x126)
            if not seen or seen[-1] != v:
                seen.append(v)
            if v & 0x1ff == 0x008:
                self.write(0x124, v)
                return self.read(0xaaaa, FRAME), seen
            time.sleep(0.001)
        return None, seen


def crc32_mpeg2(data):
    crc = 0xffffffff
    for b in data:
        crc ^= b << 24
        for _ in range(8):
            crc = (crc << 1 ^ 0x04c11db7 if crc & 0x80000000 else crc << 1) & 0xffffffff
    return crc


def crc_ok(frame):
    c = crc32_mpeg2(frame[:-4])
    t = frame[-4:]
    forms = {"be": struct.pack(">I", c), "le": struct.pack("<I", c),
             "word-swapped": struct.pack(">I", c)[2:] + struct.pack(">I", c)[:2],
             "byte-swapped words": struct.pack("<I", c)[2:] + struct.pack("<I", c)[:2]}
    return [k for k, v in forms.items() if v == t]


def unpack(frame):
    px = []
    for i in range(0, FRAME - 4, 6):
        b = frame[i:i + 6]
        px += [(b[0] & 0xf) << 8 | b[1], b[3] << 4 | b[0] >> 4,
               (b[5] & 0xf) << 8 | b[2], b[4] << 4 | b[5] >> 4]
    return px



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-d", default="/dev/spidev0.0")
    ap.add_argument("-n", type=int, default=1)
    ap.add_argument("-o", default="/tmp/fp")
    ap.add_argument("-s", type=int, default=1000000)
    ap.add_argument("--otp", action="store_true")
    ap.add_argument("--watch", type=float, default=0, help="seconds to wait for a finger")
    a = ap.parse_args()

    c = Chip(a.d, a.s)
    cid = c.chip_id()
    print("chip id 0x%08x" % cid)
    if cid >> 8 != 0x2202:
        raise SystemExit("not a 0x2202 chip, stopping")
    c.enable()
    dac = 0
    if a.otp:
        o = c.otp()
        print("otp", o.hex(" "))
        if o[0x16] and o[0x16] + o[0x17] == 0xff:
            dac = ((o[0x16] >> 4) + 1) * 0x10
        print("reg 0x5c from otp: 0x%x" % dac)
    if a.watch:
        bg = [sum(v) / 4 for v in zip(*(unpack(c.capture(dac)[0]) for _ in range(4)))]
        end, n = time.monotonic() + a.watch, 0
        while time.monotonic() < end and n < a.n:
            f, _ = c.capture(dac)
            if f is None or not crc_ok(f):
                continue
            px = unpack(f)
            diff = sum(b - v for b, v in zip(bg, px)) / len(px)
            if diff > 100:
                print("finger: frame %d, mean drop %.0f" % (n, diff))
                with open("%s-%02d.pgm" % (a.o, n), "wb") as out:
                    out.write(b"P5 %d %d 4095\n" % (W, H) + struct.pack(">%dH" % len(px), *px))
                n += 1
        print("%d finger frames" % n)
        raise SystemExit
    for n in range(a.n):
        t = time.monotonic()
        f, seen = c.capture(dac)
        if f is None:
            print("frame %d: timeout, status seen %s" % (n, [hex(v) for v in seen]))
            continue
        px = unpack(f)
        s = sorted(px)
        print("frame %d: %.0f ms, status %s, crc %s, min %d median %d max %d mean %.0f" % (
            n, (time.monotonic() - t) * 1e3, [hex(v) for v in seen], crc_ok(f) or "BAD",
            s[0], s[len(s) // 2], s[-1], sum(px) / len(px)))
        with open("%s-%02d.pgm" % (a.o, n), "wb") as out:
            out.write(b"P5 %d %d 4095\n" % (W, H) + struct.pack(">%dH" % len(px), *px))
        with open("%s-%02d.raw" % (a.o, n), "wb") as out:
            out.write(f)


if __name__ == "__main__":
    main()
