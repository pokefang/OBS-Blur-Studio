# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Lag, stability and agreement for segbench output, all at 640x360.
#   python measure.py seqdir resdir [resdir ...]
# Each resdir holds masks_640x360.u8 (one mask per displayed frame) and, for
# live runs, src.txt (which frame each mask came from).
# Columns (frames at 30 fps unless noted):
#   right, left  median k that best matches the mask at frame i to the true
#                alpha at frame i-k while the person moves (min mean abs error)
#   cut50, cut90 frames after the cut to the mirror image until the mask is
#                nearer the new truth than the old (50) / 90% of the way there
#   flick_edge   mean |mask_t - mask_t-1| x1000 in the edge band, static holds
#   flick_bg     same, away from the person (static background)
#   mae          mean |mask - truth| x1000 over the static holds (truth is the
#                vision-accurate cut, so this favours vision-accurate)
#   +gf-cur      guided filter of the shown mask against the current frame
#   +gf-x        guided filter coefficients fit on the mask's own frame,
#                applied to the current frame
import sys, os, json
import numpy as np, cv2
seq = sys.argv[1]
meta = json.load(open(f"{seq}/meta.json"))
W, H = 640, 360
N = len(meta["shift"])
ph = meta["phases"]; starts = np.cumsum([0] + [n for _, n in ph])
gt = np.stack([cv2.resize(cv2.imread(f"{seq}/m{i:03d}.png", 0), (W, H), interpolation=cv2.INTER_AREA)
               for i in range(N)]).astype(np.float32) / 255
_col = None
def colour():
    global _col
    if _col is None:
        _col = np.stack([cv2.resize(cv2.imread(f"{seq}/f{i:03d}.png"), (W, H), interpolation=cv2.INTER_AREA)
                         for i in range(N)]).astype(np.float32) / 255
    return _col

# Colour guided filter at 640x360 (radius in 640 px).
R, EPS = int(os.environ.get("GF_R", 6)), float(os.environ.get("GF_EPS", 1e-4))
def box(x): return cv2.boxFilter(x, -1, (2 * R + 1, 2 * R + 1))
def gf_coef(I, p):
    mI = [box(I[..., c]) for c in range(3)]; mp = box(p)
    cov = np.stack([box(I[..., c] * p) - mI[c] * mp for c in range(3)], -1)
    S = np.empty(p.shape + (3, 3), np.float32)
    for a in range(3):
        for b in range(3):
            S[..., a, b] = box(I[..., a] * I[..., b]) - mI[a] * mI[b] + (EPS if a == b else 0)
    A = np.linalg.solve(S, cov[..., None])[..., 0]
    B = mp - (A * np.stack(mI, -1)).sum(-1)
    return np.stack([box(A[..., c]) for c in range(3)], -1), box(B)
def refine(masks, src, mode):
    C = colour(); out = np.empty_like(masks)
    for i in range(N):
        j = src[i] if src[i] >= 0 else i
        a, b = gf_coef(C[i] if mode == "cur" else C[j], masks[i])
        out[i] = np.clip((a * C[i]).sum(-1) + b, 0, 1)
    return out

hold = []
for (name, n), s in zip(ph, starts):
    if name in ("hold",):
        hold += list(range(s + 5, s + n))
hold = np.array(hold)
core = (gt[0] > 0.5).astype(np.uint8)
edge = np.zeros((H, W), bool)
for i in hold:
    g = (gt[i] > 0.5).astype(np.uint8)
    edge |= (cv2.dilate(g, np.ones((9, 9), np.uint8)) - cv2.erode(g, np.ones((9, 9), np.uint8))) > 0
near = np.zeros((H, W), bool)
for i in range(N):
    near |= cv2.dilate((gt[i] > 0.02).astype(np.uint8), np.ones((31, 31), np.uint8)) > 0
far = ~near

def mae(a, b): return float(np.abs(a - b).mean())
def move_lag(m, lo, hi):
    ks = []
    for t in range(lo + 3, min(hi + 8, N)):
        errs = [mae(m[t], gt[t - k]) if t - k >= 0 else 9 for k in range(16)]
        k = int(np.argmin(errs))
        if 0 < k < 15 and errs[k + 1] < 9:  # parabola through the three errors around the best k
            e0, e1, e2 = errs[k - 1], errs[k], errs[k + 1]
            den = e0 - 2 * e1 + e2
            k = k + (0.5 * (e0 - e2) / den if den > 1e-12 else 0)
        ks.append(k)
    return float(np.median(ks))
def metrics(m):
    r = move_lag(m, starts[1], starts[2]); l = move_lag(m, starts[3], starts[4])
    c = starts[5]; old, new = gt[c - 1], gt[N - 1]
    e_new = [mae(m[t], new) for t in range(c, N)]; e_old = [mae(m[t], old) for t in range(c, N)]
    c50 = next((k for k, (a, b) in enumerate(zip(e_new, e_old)) if a < b), np.nan)
    e0, e1 = e_new[0], np.mean(e_new[-5:])
    c90 = next((k for k, e in enumerate(e_new) if e <= e1 + 0.1 * (e0 - e1)), np.nan)
    d = np.abs(np.diff(m, axis=0))
    pairs = [i for i in hold if i - 1 in set(hold)]
    fe = float(np.mean([d[i - 1][edge].mean() for i in pairs])) * 1000
    fb = float(np.mean([d[i - 1][far].mean() for i in pairs])) * 1000
    ma = float(np.mean([mae(m[i], gt[i]) for i in hold])) * 1000
    return r, l, c50, c90, fe, fb, ma

print(f"{'run':34s} {'right':>5s} {'left':>5s} {'cut50':>5s} {'cut90':>5s} {'flick_edge':>10s} {'flick_bg':>8s} {'mae':>6s}")
for d in sys.argv[2:]:
    f = f"{d}/masks_{W}x{H}.u8"
    if not os.path.exists(f): continue
    m = np.fromfile(f, np.uint8).reshape(-1, H, W).astype(np.float32)[:N] / 255
    src = [int(x) for x in open(f"{d}/src.txt").read().split()] if os.path.exists(f"{d}/src.txt") else list(range(N))
    runs = [(os.path.relpath(d, os.path.dirname(os.path.dirname(d))), m)]
    if os.environ.get("GF"):
        runs += [("  +gf-cur", refine(m, src, "cur")), ("  +gf-x", refine(m, src, "x"))]
    for name, mm in runs:
        r, l, c50, c90, fe, fb, ma = metrics(mm)
        print(f"{name:34s} {r:5.2f} {l:5.2f} {c50:5} {c90:5} {fe:10.2f} {fb:8.2f} {ma:6.1f}", flush=True)
