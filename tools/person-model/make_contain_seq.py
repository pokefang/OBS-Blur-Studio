# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Containment sequence: the person holds still on the left while a
# distractor off to the side moves in until it touches them, holds, and
# moves away again. Two distractors, one after the other:
#   1. "lookalike": a smaller copy of the person's head and shoulders, the
#      kind of thing the model happily keys (a photo, a poster, a second
#      person in the back),
#   2. "patch": a tall rectangle of the person's own skin and clothing
#      texture, standing in for a curtain, a drawer front or a chair back
#      in person-like colours.
# The person sways a few pixels so the scene is not frozen. Fresh noise on
# every frame.
#
#   python make_contain_seq.py still.png matte.png outdir [W H]
#
# Saves f000.png..., the person's true alpha m000.png..., the distractor's
# alpha d000.png..., and meta.json (phases, per frame distractor gap in px).
import sys, os, json
import numpy as np, cv2

still, matte, out = sys.argv[1:4]
W, H = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (1280, 720)
os.makedirs(out, exist_ok=True)
img = cv2.resize(cv2.imread(still), (W, H), interpolation=cv2.INTER_AREA).astype(np.float32)
a = cv2.resize(cv2.imread(matte, 0), (W, H), interpolation=cv2.INTER_LINEAR).astype(np.float32) / 255

# Empty room: inpaint the person out, as make_person_seq.py does.
hole = cv2.dilate((a > 0.02).astype(np.uint8), np.ones((25, 25), np.uint8))
small = cv2.resize(img.astype(np.uint8), (W // 4, H // 4), interpolation=cv2.INTER_AREA)
hs = cv2.resize(hole, (W // 4, H // 4), interpolation=cv2.INTER_NEAREST)
bg_up = cv2.resize(cv2.inpaint(small, hs, 9, cv2.INPAINT_TELEA), (W, H), interpolation=cv2.INTER_CUBIC)
hf = cv2.GaussianBlur(hole.astype(np.float32), (0, 0), 6)[..., None]
bg = img * (1 - hf) + bg_up.astype(np.float32) * hf

ys, xs = np.nonzero(a > 0.5)
px0, px1, py0 = xs.min(), xs.max(), ys.min()
SUBJECT_DX = -int(0.16 * W)  # the person stands left of centre

# Distractor 1: the person's head and shoulders at 55%, cut off at the
# bottom like a framed picture.
s = 0.55
look = cv2.resize(img, None, fx=s, fy=s, interpolation=cv2.INTER_AREA)
look_a = cv2.resize(a, None, fx=s, fy=s, interpolation=cv2.INTER_AREA)
cut = int(look.shape[0] * 0.62)
look, look_a = look[:cut], look_a[:cut]
lys, lxs = np.nonzero(look_a > 0.5)
look = look[:, lxs.min():lxs.max() + 1]
look_a = look_a[:, lxs.min():lxs.max() + 1]
look_a[-12:] *= np.linspace(1, 0, 12)[:, None]

# Distractor 2: a tall soft edged rectangle tiled from the person's face
# and shirt.
face = img[int(py0 + 0.25 * (H - py0)):int(py0 + 0.45 * (H - py0)), int(px0 + 0.35 * (px1 - px0)):int(px0 + 0.6 * (px1 - px0))]
shirt = img[int(H * 0.82):H - 4, int(px0 + 0.3 * (px1 - px0)):int(px0 + 0.7 * (px1 - px0))]
pw, ph = int(0.11 * W), int(0.5 * H)
patch = np.vstack([cv2.resize(face, (pw, ph // 2)), cv2.resize(shirt, (pw, ph - ph // 2))])
patch_a = np.ones((ph, pw), np.float32)
patch_a = cv2.GaussianBlur(patch_a, (0, 0), 2)
patch_a[:3] = patch_a[-3:] = 0
patch_a[:, :3] = patch_a[:, -3:] = 0
patch_a = cv2.GaussianBlur(patch_a, (0, 0), 1.5)


def place(canvas, src, src_a, x, y):
    """Pastes src over canvas at (x, y); returns the pasted alpha."""
    h, w = src_a.shape
    da = np.zeros((H, W), np.float32)
    x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + w, W), min(y + h, H)
    if x1 <= x0 or y1 <= y0:
        return da
    sa = src_a[y0 - y:y1 - y, x0 - x:x1 - x]
    canvas[y0:y1, x0:x1] = canvas[y0:y1, x0:x1] * (1 - sa[..., None]) + src[y0 - y:y1 - y, x0 - x:x1 - x] * sa[..., None]
    da[y0:y1, x0:x1] = sa
    return da



def right_edge(y, h):
    """The person's right edge over rows y..y+h, after the shift."""
    rows = a[max(y, 0):min(y + h, H)] > 0.5
    cols = np.nonzero(rows.any(axis=0))[0]
    return int(cols.max()) + SUBJECT_DX if len(cols) else px1 + SUBJECT_DX


phases = [("hold", 30), ("in", 40), ("touch", 30), ("out", 40), ("hold", 20)]
far_x = int(0.82 * W)
frames = []
for kind, src, src_a, y in (("lookalike", look, look_a, int(0.22 * H)), ("patch", patch, patch_a, int(0.3 * H))):
    subj_right = right_edge(y, src_a.shape[0])
    touch_x = subj_right - int(0.4 * src_a.shape[1])  # well into the person, so the two join
    x = far_x
    for name, n in phases:
        for k in range(n):
            if name == "in":
                x = int(round(far_x + (touch_x - far_x) * (k + 1) / n))
            elif name == "out":
                x = int(round(touch_x + (far_x - touch_x) * (k + 1) / n))
            elif name == "touch":
                x = touch_x
            frames.append((kind, name, src, src_a, x, y, subj_right))

rng = np.random.default_rng(11)
meta_frames = []
for i, (kind, name, src, src_a, x, y, subj_right) in enumerate(frames):
    sway = int(round(4 * np.sin(i * 2 * np.pi / 90)))
    M = np.float32([[1, 0, SUBJECT_DX + sway], [0, 1, 0]])
    fa = cv2.warpAffine(a, M, (W, H), flags=cv2.INTER_LINEAR, borderValue=0)
    ff = cv2.warpAffine(img, M, (W, H), flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
    f = bg.copy()
    # The distractor stands behind the person.
    da = place(f, src, src_a, x, y)
    f = ff * fa[..., None] + f * (1 - fa[..., None])
    f = f + rng.normal(0, 2.5, f.shape)
    cv2.imwrite(f"{out}/f{i:03d}.png", np.clip(f, 0, 255).astype(np.uint8))
    cv2.imwrite(f"{out}/m{i:03d}.png", np.clip(fa * 255, 0, 255).astype(np.uint8))
    cv2.imwrite(f"{out}/d{i:03d}.png", np.clip(da * (1 - fa) * 255, 0, 255).astype(np.uint8))
    meta_frames.append({"kind": kind, "phase": name, "gap": int(x - (subj_right + sway))})
json.dump({"size": [W, H], "frames": meta_frames}, open(f"{out}/meta.json", "w"))
print("frames", len(frames))
