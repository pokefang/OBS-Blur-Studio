# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Moving person sequence from one webcam still and its best matte.
#   python make_person_seq.py still.png matte.png outdir [W H] [speed]
# The person is cut out with the matte, the hole is inpainted to make the
# empty room, and the person slides over it: hold, right, hold, left, hold,
# then a cut to the mirror image (step response). Every frame gets fresh
# sensor-like noise so static frames are not bit identical.
# Saves f000.png..., the true alpha m000.png..., meta.json (shift per frame, phases).
import sys, os, json
import numpy as np, cv2
still, matte, out = sys.argv[1:4]
W, H = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (1280, 720)
speed = float(sys.argv[6]) if len(sys.argv) > 6 else 12.0 * W / 1280
os.makedirs(out, exist_ok=True)
img = cv2.resize(cv2.imread(still), (W, H), interpolation=cv2.INTER_AREA).astype(np.float32)
a = cv2.resize(cv2.imread(matte, 0), (W, H), interpolation=cv2.INTER_LINEAR).astype(np.float32) / 255
hole = cv2.dilate((a > 0.02).astype(np.uint8), np.ones((25, 25), np.uint8))
small = cv2.resize(img.astype(np.uint8), (W // 4, H // 4), interpolation=cv2.INTER_AREA)
hs = cv2.resize(hole, (W // 4, H // 4), interpolation=cv2.INTER_NEAREST)
bg_s = cv2.inpaint(small, hs, 9, cv2.INPAINT_TELEA)
bg_up = cv2.resize(bg_s, (W, H), interpolation=cv2.INTER_CUBIC).astype(np.float32)
hf = cv2.GaussianBlur(hole.astype(np.float32), (0, 0), 6)[..., None]
bg = img * (1 - hf) + bg_up * hf
fg = img
R = 0.1875 * W  # +-240 px at 1280
phases = [("hold", 30), ("right", int(round(2 * R / speed))), ("hold", 45), ("left", int(round(2 * R / speed))),
          ("hold", 45), ("cut", 45)]
xs, x = [], -R
for name, n in phases:
    for _ in range(n):
        x += speed if name == "right" else -speed if name == "left" else 0
        xs.append(x)
rng = np.random.default_rng(7)
cv2.imwrite(f"{out}/background.png", bg.astype(np.uint8))
for i, dx in enumerate(xs):
    M = np.float32([[1, 0, dx], [0, 1, 0]])
    fa = cv2.warpAffine(a, M, (W, H), flags=cv2.INTER_LINEAR, borderValue=0)[..., None]
    ff = cv2.warpAffine(fg, M, (W, H), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
    f = ff * fa + bg * (1 - fa)
    m = fa[..., 0]
    if i >= len(xs) - phases[-1][1]:
        f, m = f[:, ::-1], m[:, ::-1]
    f = f + rng.normal(0, 2.5, f.shape)
    cv2.imwrite(f"{out}/f{i:03d}.png", np.clip(f, 0, 255).astype(np.uint8))
    cv2.imwrite(f"{out}/m{i:03d}.png", np.clip(m * 255, 0, 255).astype(np.uint8))
json.dump({"size": [W, H], "speed": speed, "shift": xs, "phases": [[n, c] for n, c in phases]}, open(f"{out}/meta.json", "w"))
print("frames", len(xs), "speed", speed)
