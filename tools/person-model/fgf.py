# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Fast guided filter: refine a low res mask against the full res frame.
#   python fgf.py frame.png mask.png native_w native_h out.png [r eps [colour]]
# Coefficients are fit at the mask's native size, upsampled, and applied to
# the full res guide (He and Sun 2015), the step a plugin shader would run.
import sys, cv2, numpy as np
def fgf(guide_full, mask_low, r=2, eps=1e-3):
    h, w = mask_low.shape
    I = cv2.resize(guide_full, (w, h), interpolation=cv2.INTER_AREA)
    box = lambda x: cv2.boxFilter(x, -1, (2 * r + 1, 2 * r + 1))
    mI, mp = box(I), box(mask_low)
    a = (box(I * mask_low) - mI * mp) / (box(I * I) - mI * mI + eps)
    b = mp - a * mI
    H, W = guide_full.shape
    A = cv2.resize(box(a), (W, H), interpolation=cv2.INTER_LINEAR)
    B = cv2.resize(box(b), (W, H), interpolation=cv2.INTER_LINEAR)
    return np.clip(A * guide_full + B, 0, 1)

def fgf_color(img_full, mask_low, r=2, eps=1e-3):
    """Colour guide version (3x3 covariance per pixel), fit at low res."""
    h, w = mask_low.shape
    I = cv2.resize(img_full, (w, h), interpolation=cv2.INTER_AREA)
    box = lambda x: cv2.boxFilter(x, -1, (2 * r + 1, 2 * r + 1))
    p = mask_low
    mI = [box(I[..., c]) for c in range(3)]
    mp = box(p)
    cov_Ip = np.stack([box(I[..., c] * p) - mI[c] * mp for c in range(3)], -1)
    S = np.empty((h, w, 3, 3), np.float32)
    for i in range(3):
        for j in range(3):
            S[..., i, j] = box(I[..., i] * I[..., j]) - mI[i] * mI[j] + (eps if i == j else 0)
    a = np.linalg.solve(S, cov_Ip[..., None])[..., 0]
    b = mp - (a * np.stack(mI, -1)).sum(-1)
    H, W = img_full.shape[:2]
    A = cv2.resize(np.stack([box(a[..., c]) for c in range(3)], -1), (W, H), interpolation=cv2.INTER_LINEAR)
    B = cv2.resize(box(b), (W, H), interpolation=cv2.INTER_LINEAR)
    return np.clip((A * img_full).sum(-1) + B, 0, 1)


if __name__ == "__main__":
    f, m, w, h, out = sys.argv[1:6]
    r = int(sys.argv[6]) if len(sys.argv) > 6 else 2
    eps = float(sys.argv[7]) if len(sys.argv) > 7 else 1e-3
    ml = cv2.resize(cv2.imread(m, 0), (int(w), int(h)), interpolation=cv2.INTER_AREA).astype(np.float32) / 255
    if len(sys.argv) > 8 and sys.argv[8] == "colour":
        q = fgf_color(cv2.imread(f).astype(np.float32) / 255, ml, r, eps)
    else:
        q = fgf(cv2.cvtColor(cv2.imread(f), cv2.COLOR_BGR2GRAY).astype(np.float32) / 255, ml, r, eps)
    cv2.imwrite(out, (q * 255).astype(np.uint8))
