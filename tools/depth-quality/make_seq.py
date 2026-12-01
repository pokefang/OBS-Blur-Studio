# Builds a 90 frame 1280x720 test sequence from one still (ideally 16:9): a slow pan and
# zoom (known affine per frame) plus a feathered cutout that moves across.
# Saves frames, per frame affines (base -> frame) and cutout masks.
#   python make_seq.py base.png outdir
import sys, os, json
import numpy as np
import cv2

base_path, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
base = cv2.imread(base_path, cv2.IMREAD_COLOR)
BH, BW = base.shape[:2]
FW, FH, N = 1280, 720, 90

# Cutout: a feathered ellipse from the lower middle of the still (sizes are
# fractions of the still, so any 16:9 image works).
cx, cy = int(0.5756 * BW), int(0.7878 * BH)
ax, ay = int(0.0756 * BW), int(0.0781 * BH)
x0, y0, x1, y1 = cx - ax - 12, cy - ay - 12, cx + ax + 12, cy + ay + 12
patch = base[y0:y1, x0:x1].copy()
pm = np.zeros(patch.shape[:2], np.float32)
cv2.ellipse(pm, (cx - x0, cy - y0), (ax, ay), 0, 0, 360, 1.0, -1)
pm = cv2.GaussianBlur(pm, (0, 0), 3)
S = 1.4
patch = cv2.resize(patch, None, fx=S, fy=S, interpolation=cv2.INTER_LINEAR)
pm = cv2.resize(pm, None, fx=S, fy=S, interpolation=cv2.INTER_LINEAR)
ph, pw = pm.shape

meta = []
for i in range(N):
    t = i / (N - 1)
    e = 0.5 - 0.5 * np.cos(np.pi * t)  # ease in and out
    k = (FW / BW) * (1.05 + 0.15 * e)
    ccx, ccy = BW * (0.4869 + 0.0363 * e), BH * (0.5 - 0.0182 * e)
    A = np.array([[k, 0, FW / 2 - k * ccx], [0, k, FH / 2 - k * ccy]], np.float64)
    f = cv2.warpAffine(base, A, (FW, FH), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REFLECT)
    # Cutout moves left to right with a slight bob, in frame coordinates.
    px = int(round(120 + (FW - 240 - pw) * t))
    py = int(round(470 + 25 * np.sin(2 * np.pi * t)))
    m = np.zeros((FH, FW), np.float32)
    m[py:py + ph, px:px + pw] = pm
    roi = f[py:py + ph, px:px + pw].astype(np.float32)
    a = pm[..., None]
    f[py:py + ph, px:px + pw] = np.clip(roi * (1 - a) + patch.astype(np.float32) * a, 0, 255).astype(np.uint8)
    cv2.imwrite(f"{out}/f{i:03d}.png", f)
    cv2.imwrite(f"{out}/m{i:03d}.png", (m * 255).astype(np.uint8))
    meta.append(A.tolist())
json.dump({"affine_base_to_frame": meta, "size": [FW, FH]}, open(f"{out}/meta.json", "w"))
print("frames", N)
