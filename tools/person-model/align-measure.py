# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# How well the cutout lines up with the picture it is shown on, and how
# far that picture is held back, from tools/headless-test/headless-test.m align.
#   python align-measure.py seqdir resdir [resdir ...]
# seqdir is a make_person_seq.py folder; each resdir holds rgba_640x360.u8,
# the filter's Result view every frame (premultiplied colour and alpha,
# every other pixel of the 1280x720 output).
#
# For each shown frame i:
#   picture  which input frame j the picture is: the one whose pixels match
#            the shown colour best where the cutout is solid (every frame
#            has fresh noise, so the match is exact). i - j is the delay.
#   offset   the shift k (frames) for which the shown alpha best matches the
#            true outline of frame j - k: 0 is lined up, 2 is a cutout two
#            frames behind its picture. Sub-frame by a parabola, as in
#            measure.py.
# Columns: delay (median frames, and its range while playing), offset
# while the person moves right and left (median), and frames where the
# picture is not a single fixed delay behind.
import sys, json
import numpy as np, cv2

seq = sys.argv[1]
meta = json.load(open(f"{seq}/meta.json"))
N = len(meta["shift"])
ph = meta["phases"]
starts = np.cumsum([0] + [n for _, n in ph])
W, H = 640, 360


def load(p, grey=False):
    im = cv2.imread(p, 0 if grey else cv2.IMREAD_COLOR)
    return im[::2, ::2].astype(np.float32)  # the same pixels the test keeps


frames = np.stack([load(f"{seq}/f{i:03d}.png")[..., ::-1] for i in range(N)])  # RGB
truth = np.stack([load(f"{seq}/m{i:03d}.png", True) for i in range(N)]) / 255.0


def picture_of(rgb, a, i):
    solid = a > 0.97
    if solid.sum() < 500:
        return None
    best, bj = 1e9, None
    for j in range(max(0, i - 8), i + 1):
        e = np.abs(rgb[solid] / a[solid, None] - frames[j][solid]).mean()
        if e < best:
            best, bj = e, j
    return bj


def offset(a, j):
    errs = [np.abs(a - truth[j - k]).mean() if 0 <= j - k < N else 9 for k in range(-3, 9)]
    m = int(np.argmin(errs))
    k = m - 3
    if 0 < m < len(errs) - 1 and errs[m - 1] < 9 and errs[m + 1] < 9:
        e0, e1, e2 = errs[m - 1], errs[m], errs[m + 1]
        den = e0 - 2 * e1 + e2
        if den > 1e-12:
            k += 0.5 * (e0 - e2) / den
    return k


print(f"{'run':24s} {'delay':>6s} {'range':>7s} {'right':>6s} {'left':>6s} {'odd':>4s}")
for d in sys.argv[2:]:
    raw = np.fromfile(f"{d}/rgba_{W}x{H}.u8", np.uint8).reshape(-1, H, W, 4)[:N].astype(np.float32) / 255.0
    delays, offs = {}, {"right": [], "left": []}
    for i in range(10, N):
        rgb, a = raw[i, ..., :3] * 255.0, raw[i, ..., 3]
        j = picture_of(rgb, a, i)
        if j is None:
            continue
        delays[i] = i - j
        for name, lo, hi in (("right", starts[1], starts[2]), ("left", starts[3], starts[4])):
            if lo + 4 <= i < hi:
                offs[name].append(offset(a, j))
    dv = np.array(list(delays.values()))
    med = int(np.median(dv))
    odd = int((dv != med).sum())
    name = d.rstrip("/").split("/")[-1]
    print(f"{name:24s} {med:6d} {dv.min():3d}..{dv.max():<3d} {np.median(offs['right']):6.2f} "
          f"{np.median(offs['left']):6.2f} {odd:4d}")
