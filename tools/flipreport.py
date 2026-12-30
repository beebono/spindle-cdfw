#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Milestone M1: what fliplog's logs say about opening the lid.

    flipreport.py [-v] LOG.csv...      -v lists every opening

Each opening is measured the way a live tracker could: from the hall switch's
release, back over the samples just before it to where the motion began, then
forward, integrating the gyro about the screen's normal (Z, + opens), until the
rate collapses.

  travel    the whole angle, deg
  release   the angle already turned when the hall switch reported open, deg
  lead      from the start of the motion to that report, ms
  after     from that report to the end of the motion, ms
  peak      the highest rate, deg/s

The gyro sees the lid against the world, so a base that turns during the flip
is in the angle: that is the spread this is here to measure. Closings are not
measured; the hall switch alone handles them.
"""
import bisect
import statistics as st
import sys

LSB = 16.4              # counts per deg/s
BACK_US = 300_000       # how far before the release the motion can start
MOVING = 10.0           # deg/s: walking back, the lid is still turning
HALF_WAY = 45.0         # deg: a stop before this is a stall, not the end
COLLAPSED = 0.10        # of the peak rate (and at least 20 deg/s)
COLLAPSED_US = 40_000   # for this long
LONGEST_US = 2_500_000


def load(path):
    t, z, torn, hall = [], [], [], []
    for line in open(path):
        if line.startswith("#"):
            continue
        p = line.strip().split(",")
        if len(p) == 3 and p[1] == "hall":
            hall.append((int(p[0]), int(p[2])))
        elif len(p) == 8:
            t.append(int(p[0]))
            z.append(int(p[3]) / LSB)
            torn.append(int(p[7]) >= 4)
    # a value still torn after four reads can be 256 counts out: use its neighbours
    for i in range(1, len(z) - 1):
        if torn[i]:
            z[i] = st.median((z[i - 1], z[i], z[i + 1]))
    return t, z, hall


def opening(t, z, th, until):
    h = bisect.bisect(t, th)
    first = bisect.bisect(t, th - BACK_US)
    rest = [x for x in z[bisect.bisect(t, th - 5 * BACK_US):first] if abs(x) < 30]
    bias = max(-5.0, min(5.0, st.median(rest))) if rest else 0.0

    i = h
    while i > first and z[i - 1] - bias > MOVING:
        i -= 1
    angle = peak = 0.0
    release = quiet = None
    j = i
    while j + 1 < len(t) and t[j] < min(until, th + LONGEST_US):
        a, b, dt = z[j] - bias, z[j + 1] - bias, (t[j + 1] - t[j]) / 1e6
        if release is None and t[j + 1] >= th:
            part = max(th - t[j], 0) / 1e6
            release = angle + (a + (a + (b - a) * part / dt)) / 2 * part
        angle += (a + b) / 2 * dt
        peak = max(peak, b)
        j += 1
        if t[j] > th and angle > HALF_WAY and b < max(20.0, COLLAPSED * peak):
            quiet = quiet or t[j]
            if t[j] - quiet >= COLLAPSED_US:
                break
        else:
            quiet = None
    return dict(at=th / 1e6, travel=angle, release=release or 0.0, peak=peak,
                lead=(th - t[i]) / 1e3, after=((quiet or t[j]) - th) / 1e3)


def main():
    args = [a for a in sys.argv[1:] if a != "-v"]
    if not args:
        sys.exit(__doc__)
    keys = ("travel", "release", "lead", "after", "peak")
    every = []
    for path in args:
        t, z, hall = load(path)
        rows = [opening(t, z, th, hall[n + 1][0] if n + 1 < len(hall) else t[-1])
                for n, (th, closed) in enumerate(hall) if n and not closed]
        every += rows
        print("%s: %d openings" % (path, len(rows)))
        if "-v" in sys.argv:
            print("  %9s" % "at s" + "".join("%9s" % k for k in keys))
            for r in rows:
                print("  %9.2f" % r["at"] + "".join("%9.1f" % r[k] for k in keys))
        for k in keys:
            v = [r[k] for r in rows]
            if v:
                print("  %-8s median %6.1f  sd %5.1f  range %.1f to %.1f"
                      % (k, st.median(v), st.pstdev(v), min(v), max(v)))
    if every:
        full = st.median(r["travel"] for r in every)
        off = [abs(r["travel"] - full) / full * 100 for r in every]
        print("all %d: full travel %.1f deg (median); within 10%% of it: %d, within 15%%: %d, worst %.0f%% off"
              % (len(off), full, sum(x <= 10 for x in off), sum(x <= 15 for x in off), max(off)))


main()
