# Builds a 1280x720 "move then stop" sequence from one still (ideally
# 16:9) for measuring how far depth, and a Depth Key matte, trail a moving
# subject. The camera holds still. A feathered cutout from the lower middle
# of the still (the same patch make_seq.py uses, which depth models read as
# near) sits still, moves right at a steady speed, stops, then moves back
# left and stops again. Last, the picture cuts to its mirror image and
# holds, for a step response.
#   python make_lag_seq.py base.png outdir [speed_px_per_frame]
# Saves f000.png..., the cutout's mask m000.png..., and meta.json with the
# cutout's left and right edge (x, frame pixels) per frame and the phases.
# The cut frames repeat the last position, mirrored.
import sys, os, json
import numpy as np
import cv2

base_path, out = sys.argv[1], sys.argv[2]
speed = float(sys.argv[3]) if len(sys.argv) > 3 else 12.0
os.makedirs(out, exist_ok=True)
base = cv2.imread(base_path, cv2.IMREAD_COLOR)
BH, BW = base.shape[:2]
FW, FH = 1280, 720

# Background: the still scaled to cover the frame.
k = max(FW / BW, FH / BH)
bg = cv2.resize(base, (int(round(BW * k)), int(round(BH * k))), interpolation=cv2.INTER_AREA)
oy, ox = (bg.shape[0] - FH) // 2, (bg.shape[1] - FW) // 2
bg = bg[oy:oy + FH, ox:ox + FW]

# Cutout, as in make_seq.py.
cx, cy = int(0.5756 * BW), int(0.7878 * BH)
ax, ay = int(0.0756 * BW), int(0.0781 * BH)
x0, y0, x1, y1 = cx - ax - 12, cy - ay - 12, cx + ax + 12, cy + ay + 12
patch = base[y0:y1, x0:x1].copy()
pm = np.zeros(patch.shape[:2], np.float32)
cv2.ellipse(pm, (cx - x0, cy - y0), (ax, ay), 0, 0, 360, 1.0, -1)
pm = cv2.GaussianBlur(pm, (0, 0), 3)
S = 1.4 * k
patch = cv2.resize(patch, None, fx=S, fy=S, interpolation=cv2.INTER_LINEAR)
pm = cv2.resize(pm, None, fx=S, fy=S, interpolation=cv2.INTER_LINEAR)
ph, pw = pm.shape
cols = np.where(pm.max(axis=0) > 0.5)[0]
edge_l, edge_r = int(cols[0]), int(cols[-1])

# Phases, in frames: hold, move right, hold, move left, hold.
HOLD0, HOLD1, HOLD2 = 30, 45, 45
x_start = 0.30 * FW
x_end = 0.62 * FW
move = int(round((x_end - x_start) / speed))
phases = [("hold", HOLD0), ("right", move), ("hold", HOLD1), ("left", move), ("hold", HOLD2), ("cut", HOLD2)]
xs = []
x = x_start
for name, n in phases:
    for _ in range(n):
        if name == "right":
            x += speed
        elif name == "left":
            x -= speed
        xs.append(x)

py = int(0.40 * FH)
meta = {"size": [FW, FH], "speed": speed, "phases": [[n, c] for n, c in phases], "left": [], "right": []}
for i, xf in enumerate(xs):
    f = bg.copy()
    px = int(round(xf))
    m = np.zeros((FH, FW), np.float32)
    m[py:py + ph, px:px + pw] = pm[:FH - py, :FW - px]
    a = m[..., None]
    p = np.zeros_like(f, np.float32)
    p[py:py + ph, px:px + pw] = patch[:FH - py, :FW - px]
    f = np.clip(f * (1 - a) + p * a, 0, 255).astype(np.uint8)
    if i >= len(xs) - HOLD2:
        f, m = f[:, ::-1].copy(), m[:, ::-1].copy()
    cv2.imwrite(f"{out}/f{i:03d}.png", f)
    cv2.imwrite(f"{out}/m{i:03d}.png", (m * 255).astype(np.uint8))
    meta["left"].append(px + edge_l)
    meta["right"].append(px + edge_r)
meta["band"] = [py + int(0.3 * ph), py + int(0.7 * ph)]
json.dump(meta, open(f"{out}/meta.json", "w"))
print("frames", len(xs), "move frames", move, "speed", speed, "px per frame")
