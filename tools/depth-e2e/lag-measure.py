# How far depth trails the picture, from lag-e2e.m output.
#   python3 lag-measure.py lag_sequence_dir out_dir
# lag_sequence_dir is the make_lag_seq.py folder the test played; out_dir
# holds one folder per setup with depth_640x360.u8 (Depth Blur's Depth map
# view, near is bright). All results are in frames at 30 fps.
#
#   right, left: while the cutout moves, the shift k that best lines up the
#           depth across the cutout's path with where the cutout was k
#           frames before (cross-correlation of profiles through the
#           cutout), median over the move.
#   stop90: after it stops, frames until the depth along its path has come
#           90% of the way to where it ends up.
#   cut10, cut50, cut90: after the cut to the mirror image, frames until the
#           whole depth map has come 10%, 50% and 90% of the way to its new
#           steady state. cut10 is close to the pure delay; the gap from
#           cut10 to cut90 is smoothing and the model's own settling.
import json
import os
import sys

import numpy as np

seq, out = sys.argv[1], sys.argv[2]
meta = json.load(open(f"{seq}/meta.json"))
left = np.array(meta["left"], np.float64) / 2.0
right = np.array(meta["right"], np.float64) / 2.0
b0, b1 = (v // 2 for v in meta["band"])
phases = meta["phases"]
starts = np.cumsum([0] + [n for _, n in phases])
W, H = 640, 360
xa, xb = int(left.min()), int(right.max()) + 1
N = len(right)

import cv2  # noqa: E402

masks = np.stack([cv2.resize(cv2.imread(f"{seq}/m{i:03d}.png", 0), (W, H), interpolation=cv2.INTER_AREA)
                  for i in range(N)]).astype(np.float32) / 255.0
q = masks[:, b0:b1, xa:xb].mean(axis=1)


def norm(v):
    v = v - v.mean()
    n = np.linalg.norm(v)
    return v / n if n > 1e-9 else v


def move_lag(d, lo, hi):
    lags = []
    for t in range(lo + 4, min(hi + 10, N)):
        best, bk = -2.0, 0
        for k in range(0, 31):
            if t - k < lo - 1:
                break
            c = float(np.dot(norm(d[t]), norm(q[t - k])))
            if c > best:
                best, bk = c, k
        lags.append(bk)
    return float(np.median(lags))


def progress(x, a, b):
    """How far x has come from a towards b, 0..1, by projection."""
    v = (b - a).ravel()
    n = float(np.dot(v, v))
    return float(np.dot((x - a).ravel(), v) / n) if n > 1e-9 else float("nan")


def frames_to(series, level):
    for t, p in enumerate(series):
        if p >= level:
            return t
    return float("nan")


print(f"{'setup':20s} {'right':>6s} {'left':>6s} {'stop90':>7s} {'cut10':>6s} {'cut50':>6s} {'cut90':>6s}")
for name in sorted(os.listdir(out)):
    f = f"{out}/{name}/depth_{W}x{H}.u8"
    if not os.path.exists(f):
        continue
    D = np.fromfile(f, np.uint8).reshape(-1, H, W).astype(np.float32) / 255.0
    d = D[:, b0:b1, xa:xb].mean(axis=1)
    lag_r = move_lag(d, starts[1], starts[2])
    lag_l = move_lag(d, starts[3], starts[4])
    stop = starts[2]
    final = d[starts[3] - 5:starts[3]].mean(axis=0)
    stop90 = frames_to([progress(d[t], d[stop - 1], final) for t in range(stop, starts[3])], 0.9)
    cut = starts[5]
    A = D[cut - 5:cut].mean(axis=0)
    B = D[N - 5:N].mean(axis=0)
    p = [progress(D[t], A, B) for t in range(cut, N)]
    print(f"{name:20s} {lag_r:6.1f} {lag_l:6.1f} {stop90:7} {frames_to(p, 0.1):6} {frames_to(p, 0.5):6} "
          f"{frames_to(p, 0.9):6}")
