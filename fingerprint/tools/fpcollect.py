#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Guided fingerprint capture for the matching experiments (Goodix GF3208, spidev).
  fpcollect.py LABEL COUNT [-s 8000000] [-o /root/fpdata]
Takes a background from the empty sensor, then COUNT touches: green LED on = put the finger on,
a short buzz and LED off = captured, lift it. Each touch is saved as LABEL-NNN.i16: 108x88
little-endian int16, background minus frame (ridges positive). Detection and settling follow the
open libfprint driver for this die (goodix-gxfp3200-linux). The files are biometric data: keep
them private and never commit or publish them."""
import argparse
import os
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fpcap import Chip, W, H, crc_ok, unpack           # noqa: E402

BORDER = 4
INNER = [y * W + x for y in range(BORDER, H - BORDER) for x in range(BORDER, W - BORDER)]
LED = "/sys/class/leds/green:indicator/brightness"


def led(on):
    try:
        open(LED, "w").write("255" if on else "0")
    except OSError:
        pass


def buzz():
    v = os.path.join(os.path.dirname(os.path.abspath(__file__)), "vibtest.py")
    if os.path.exists(v):
        subprocess.Popen([sys.executable, v, "40"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def frame(c, dac):
    for _ in range(5):
        f, _ = c.capture(dac)
        if f is not None and crc_ok(f):
            return unpack(f)
    raise SystemExit("no valid frame from the sensor")


def score(bg, px):
    return sum(abs(bg[i] - px[i]) for i in INNER) / len(INNER)


def background(c, dac):
    """Mean of four empty frames and the frame-to-frame noise; repeated while something moves."""
    for _ in range(10):
        fr = [frame(c, dac) for _ in range(4)]
        bg = [sum(v) / 4 for v in zip(*fr)]
        noise = max(score(bg, f) for f in fr)
        if noise <= 15:
            return bg, noise
        time.sleep(0.3)
    raise SystemExit("sensor not quiet (finger on it?): noise %.0f" % noise)


ap = argparse.ArgumentParser()
ap.add_argument("label")
ap.add_argument("count", type=int)
ap.add_argument("-d", default="/dev/spidev0.0")
ap.add_argument("-s", type=int, default=8000000)
ap.add_argument("-o", default="/root/fpdata")
a = ap.parse_args()
os.makedirs(a.o, mode=0o700, exist_ok=True)

c = Chip(a.d, a.s)
if c.chip_id() >> 8 != 0x2202:
    raise SystemExit("not a 0x2202 chip")
c.enable()
o = c.otp()
dac = ((o[0x16] >> 4) + 1) * 0x10 if o[0x16] and o[0x16] + o[0x17] == 0xff else 0
led(False)
bg, noise = background(c, dac)
thr = min(150, max(60, 8 * noise))
print("background taken, noise %.1f, finger threshold %.0f, reg 0x5c 0x%x" % (noise, thr, dac), flush=True)

n = 0
start = len([f for f in os.listdir(a.o) if f.startswith(a.label + "-")])
while n < a.count:
    led(True)
    t0 = time.monotonic()
    px = frame(c, dac)
    s = score(bg, px)
    while s < thr:
        if time.monotonic() - t0 > 60:
            led(False)
            raise SystemExit("no finger for 60 s, stopping after %d" % n)
        px = frame(c, dac)
        s = score(bg, px)
    # settle: until the contact score rises by less than 3 % (2 to 6 frames)
    for k in range(6):
        px2 = frame(c, dac)
        s2 = score(bg, px2)
        done = k >= 1 and s2 < s * 1.03
        px, s = px2, s2
        if done:
            break
    if s < thr:                     # lifted while settling
        continue
    diff = [max(-32768, min(32767, int(round(b - v)))) for b, v in zip(bg, px)]
    name = "%s-%03d.i16" % (a.label, start + n)
    with open(os.path.join(a.o, name), "wb") as f:
        f.write(struct.pack("<%dh" % len(diff), *diff))
    n += 1
    led(False)
    buzz()
    print("%s: contact %.0f (%d of %d)" % (name, s, n, a.count), flush=True)
    t0 = time.monotonic()
    while score(bg, frame(c, dac)) > thr / 2:
        if time.monotonic() - t0 > 20:
            break
    time.sleep(0.25)
led(False)
print("done: %d touches of %s in %s" % (n, a.label, a.o))
