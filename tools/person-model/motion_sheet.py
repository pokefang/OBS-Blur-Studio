# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# One mid-move frame over green, per live run: the mask as shown, and with
# gf-x (guided filter coefficients fit on the mask's own frame, applied to
# the shown frame). Red outline: where the person really is.
#   python motion_sheet.py seqdir out.png frame live_run_dir [...]
import sys, os, numpy as np, cv2
seq, out, t = sys.argv[1], sys.argv[2], int(sys.argv[3])
runs = sys.argv[4:]
W, H = 640, 360
f = cv2.resize(cv2.imread(f"{seq}/f{t:03d}.png"), (W, H), interpolation=cv2.INTER_AREA).astype(np.float32) / 255
g = cv2.resize(cv2.imread(f"{seq}/m{t:03d}.png", 0), (W, H)).astype(np.float32) / 255
green = np.array([60, 200, 60], np.float32) / 255
R, EPS = 6, 1e-3
box = lambda x: cv2.boxFilter(x, -1, (2 * R + 1, 2 * R + 1))
def gfx(I0, I1, p):
    mI = [box(I0[..., c]) for c in range(3)]; mp = box(p)
    cov = np.stack([box(I0[..., c] * p) - mI[c] * mp for c in range(3)], -1)
    S = np.empty(p.shape + (3, 3), np.float32)
    for a in range(3):
        for b in range(3):
            S[..., a, b] = box(I0[..., a] * I0[..., b]) - mI[a] * mI[b] + (EPS if a == b else 0)
    A = np.linalg.solve(S, cov[..., None])[..., 0]; B = mp - (A * np.stack(mI, -1)).sum(-1)
    return np.clip((np.stack([box(A[..., c]) for c in range(3)], -1) * I1).sum(-1) + box(B), 0, 1)
def comp(a, label):
    c = f * a[..., None] + green * (1 - a[..., None])
    edge = cv2.Canny((g * 255).astype(np.uint8), 50, 150) > 0
    c[edge] = (0, 0, 1)  # red: where the person really is
    c = (c * 255).astype(np.uint8)
    cv2.putText(c, label, (8, 24), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (255, 255, 255), 2)
    return c
rows = []
for d in runs:
    m = np.fromfile(f"{d}/masks_{W}x{H}.u8", np.uint8).reshape(-1, H, W)[t].astype(np.float32) / 255
    src = [int(x) for x in open(f"{d}/src.txt").read().split()]
    j = src[t]
    f0 = cv2.resize(cv2.imread(f"{seq}/f{j:03d}.png"), (W, H), interpolation=cv2.INTER_AREA).astype(np.float32) / 255
    name = os.path.basename(d)
    rows.append(np.concatenate([comp(m, f"{name}: mask from frame {j}, shown {t}"), comp(gfx(f0, f, m), f"{name} + gf-x")], 1))
cv2.imwrite(out, np.concatenate(rows, 0))
