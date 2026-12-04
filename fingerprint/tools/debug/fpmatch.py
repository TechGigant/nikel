#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Score fingerprint captures of fpcollect.py against each other (run on the PC, needs numpy).
  fpmatch.py DIR [--enrol N] [--threshold 0.88]
Files FINGER.SESSION-NNN.i16; the session named "enrol" (first N frames) is a finger's reference
set, every other session is probes. A probe's score against a finger is its best score over that
finger's references. Prints the genuine and impostor score distributions.

The matcher is our own implementation of masked normalised cross-correlation (Padfield, "Masked
object registration in the Fourier domain", IEEE TIP 2012) with the parameters the open driver
for this die reports as working: 3 px border cut, 11x11 local normalisation, contact mask, all
translations at rotations -12..12 degrees, at least 35 % overlap."""
import argparse
import glob
import os
import sys

import numpy as np

W, H, CROP, N = 108, 88, 3, 256
ROT = (-12, -6, 0, 6, 12)
OVERLAP = 0.35


def box(a, k):
    """Mean over a k x k window (edges: over what is inside)."""
    p = k // 2
    c = np.cumsum(np.cumsum(np.pad(a, ((p + 1, p), (p + 1, p))), 0), 1)
    return (c[k:, k:] - c[:-k, k:] - c[k:, :-k] + c[:-k, :-k])


def prep(raw):
    """Difference frame -> locally normalised image and contact mask."""
    a = raw.reshape(H, W).astype(np.float64)[CROP:H - CROP, CROP:W - CROP]
    ones = box(np.ones_like(a), 11)
    mean = box(a, 11) / ones
    var = np.maximum(box(a * a, 11) / ones - mean * mean, 0)
    std = np.sqrt(var)
    level = box(np.abs(a), 11) / ones
    # contact: where the finger changed the reading and there is ridge structure
    mask = (level > 0.35 * np.percentile(level, 90)) & (std > 0.25 * np.percentile(std, 90))
    img = np.where(mask, (a - mean) / np.maximum(std, 1e-6), 0.0)
    return img, mask.astype(np.float64)


def rotate(img, mask, deg):
    if deg == 0:
        return img, mask
    h, w = img.shape
    t = np.deg2rad(deg)
    yy, xx = np.mgrid[0:h, 0:w]
    cy, cx = (h - 1) / 2, (w - 1) / 2
    xs = np.cos(t) * (xx - cx) + np.sin(t) * (yy - cy) + cx
    ys = -np.sin(t) * (xx - cx) + np.cos(t) * (yy - cy) + cy
    x0, y0 = np.floor(xs).astype(int), np.floor(ys).astype(int)
    fx, fy = xs - x0, ys - y0
    ok = (x0 >= 0) & (y0 >= 0) & (x0 < w - 1) & (y0 < h - 1)
    x0, y0 = np.clip(x0, 0, w - 2), np.clip(y0, 0, h - 2)

    def samp(a):
        return ((a[y0, x0] * (1 - fx) + a[y0, x0 + 1] * fx) * (1 - fy) +
                (a[y0 + 1, x0] * (1 - fx) + a[y0 + 1, x0 + 1] * fx) * fy)
    m = np.where(ok, samp(mask), 0) > 0.99
    return np.where(m, samp(img), 0.0), m.astype(np.float64)


class Ref:
    """A reference frame with the transforms a comparison needs, computed once."""
    def __init__(self, raw):
        img, mask = prep(raw)
        self.area = mask.sum()
        self.F = np.conj(np.fft.rfft2(img, (N, N)))
        self.F2 = np.conj(np.fft.rfft2(img * img, (N, N)))
        self.M = np.conj(np.fft.rfft2(mask, (N, N)))


class Probe:
    def __init__(self, raw):
        img, mask = prep(raw)
        self.rot = []
        for d in ROT:
            i, m = rotate(img, mask, d)
            self.rot.append((m.sum(), np.fft.rfft2(i, (N, N)), np.fft.rfft2(i * i, (N, N)),
                             np.fft.rfft2(m, (N, N))))


def score(p, r):
    best = 0.0
    for area, F, F2, M in p.rot:
        need = OVERLAP * min(area, r.area)
        if need < 200:
            continue
        inv = lambda x: np.fft.irfft2(x, (N, N))
        n = inv(M * r.M)                      # overlapping pixels per shift
        sp, sr = inv(F * r.M), inv(M * r.F)   # sums of each image inside the overlap
        num = inv(F * r.F) - sp * sr / np.maximum(n, 1)
        vp = inv(F2 * r.M) - sp * sp / np.maximum(n, 1)
        vr = inv(M * r.F2) - sr * sr / np.maximum(n, 1)
        den = np.sqrt(np.maximum(vp, 0) * np.maximum(vr, 0))
        ok = (n >= need) & (den > 1e-6 * den.max())
        if ok.any():
            best = max(best, float((num[ok] / den[ok]).max()))
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--enrol", type=int, default=30)
    ap.add_argument("--threshold", type=float, default=0.88)
    ap.add_argument("--overlap", type=float, default=0.35, help="least overlap, share of the smaller contact area")
    ap.add_argument("--rot", default="-12,-6,0,6,12", help="rotations tried, degrees")
    ap.add_argument("--top", type=int, default=1, help="score = mean of the best TOP references")
    a = ap.parse_args()
    global OVERLAP, ROT
    OVERLAP = a.overlap
    ROT = tuple(float(x) for x in a.rot.split(","))
    refs, probes = {}, []
    for f in sorted(glob.glob(os.path.join(a.dir, "*.i16"))):
        name = os.path.basename(f)[:-4]
        label, _, idx = name.rpartition("-")
        finger, _, session = label.partition(".")
        raw = np.fromfile(f, dtype="<i2")
        if raw.size != W * H:
            continue
        if session == "enrol":
            if len(refs.setdefault(finger, [])) < a.enrol:
                refs[finger].append(Ref(raw))
        else:
            probes.append((finger, name, Probe(raw)))
    if not refs or not probes:
        sys.exit("need FINGER.enrol-NNN.i16 reference frames and other sessions as probes")
    print("references: " + ", ".join("%s %d" % (k, len(v)) for k, v in refs.items()))
    gen, imp = [], []
    for finger, name, p in probes:
        for rf, rl in refs.items():
            s = float(np.mean(sorted((score(p, r) for r in rl), reverse=True)[:a.top]))
            (gen if rf == finger else imp).append((s, name, rf))
    for title, d in (("genuine", gen), ("impostor", imp)):
        if not d:
            continue
        v = np.array([x[0] for x in d])
        print("%s: %d comparisons, min %.3f  5%% %.3f  median %.3f  95%% %.3f  max %.3f" % (
            title, len(v), v.min(), np.percentile(v, 5), np.median(v), np.percentile(v, 95), v.max()))
    if gen:
        g = np.array([x[0] for x in gen])
        print("false rejects at %.2f: %d of %d (%.1f %%)" % (a.threshold, (g < a.threshold).sum(), len(g),
                                                         100 * (g < a.threshold).mean()))
    if imp:
        i = np.array([x[0] for x in imp])
        print("false accepts at %.2f: %d of %d" % (a.threshold, (i >= a.threshold).sum(), len(i)))
        for s, name, rf in sorted(imp, reverse=True)[:5]:
            print("  highest impostor: %.3f  %s against %s" % (s, name, rf))
    if gen and imp:
        g, i = np.array([x[0] for x in gen]), np.array([x[0] for x in imp])
        for t in np.arange(0.60, 0.96, 0.04):
            print("  threshold %.2f: false rejects %5.1f %%, false accepts %d of %d" % (
                t, 100 * (g < t).mean(), (i >= t).sum(), len(i)))


if __name__ == "__main__":
    main()
