#!/usr/bin/env python3
"""The red frames of two headless runs of vblanklag.nds (main9.c), core.frame_at_vblank off and on, each with A pressed
from the same frame (headless.input) and every frame dumped (headless.dump_every=1):
    python3 -I check.py <dump dir, off> <dump dir, on>
With it on, the press must show exactly one frame sooner, and the release too.
"""
import os, sys

def red(path):
    with open(path, "rb") as f:
        data = f.read()
    # P6, "<w> <h>", 255, then RGB: the top screen's first row, then the bottom's (dump_ppm)
    parts = data.split(b"\n", 3)
    w, h = (int(v) for v in parts[1].split())
    px = parts[3]
    for y in (0, h // 2):
        r, g, b = px[y * w * 3:y * w * 3 + 3]
        if r > 200 and g < 50 and b < 50:
            return True
    return False

def red_frames(d):
    frames = sorted(int(n[5:-4]) for n in os.listdir(d) if n.startswith("frame") and n.endswith(".ppm"))
    if not frames:
        sys.exit("FAIL: no dumps in " + d)
    return [n for n in frames if red(os.path.join(d, "frame%d.ppm" % n))]

off, on = red_frames(sys.argv[1]), red_frames(sys.argv[2])
print("red frames, off:", off)
print("red frames, on: ", on)
if not off or not on:
    sys.exit("FAIL: the press never showed")
if on[0] != off[0] - 1 or on[-1] != off[-1] - 1 or len(on) != len(off):
    sys.exit("FAIL: with core.frame_at_vblank the press should show one frame sooner, and the release too")
print("ok: the press shows at frame %d with core.frame_at_vblank, %d without" % (on[0], off[0]))
