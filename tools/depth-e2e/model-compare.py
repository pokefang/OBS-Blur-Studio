# Flicker, lag and render time from tools/depth-e2e/model-e2e.m output.
#   python3 model-compare.py sequence_dir out_dir
# sequence_dir is the make_seq.py folder the test played (forward, then
# backward). out_dir holds standard/, stable/ and switch/, each with
# depth_640x360.u8 (every frame of Depth Blur's Depth map view) and
# frames.csv.
#
# Flicker is measured as in tools/depth-quality/metrics.py, but on what the
# plugin really shows (after its smoothing and edge refinement, at the real
# frame rate): undo the known camera motion between frames, mask out the
# moving cutout and the border, and take mean |D_t - D_t-1| in percent of
# the depth range, raw and after a scale and shift fit. Lower is steadier.
#
# Lag, for the switching run: for each frame, the L (0..20) for which the
# Standard or the Stable run's frame t-L looks most like it. Frozen depth
# would show as L growing frame after frame.
#
# Writes compare_fNNN.png (input, Standard, Stable) and flicker_map.png
# (where each model flickers, averaged over the run) into out_dir.
import csv
import json
import sys

import cv2
import numpy as np

seq, out = sys.argv[1], sys.argv[2]
meta = json.load(open(f"{seq}/meta.json"))
FW, FH = meta["size"]
N = len(meta["affine_base_to_frame"])
EW, EH = 640, 360
s = EW / FW
A = [np.vstack([np.array(a), [0, 0, 1]]) for a in meta["affine_base_to_frame"]]
S = np.diag([s, s, 1.0])
ker = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (49, 49))
masks = [cv2.dilate((cv2.resize(cv2.imread(f"{seq}/m{i:03d}.png", 0), (EW, EH)) > 8).astype(np.uint8), ker) > 0
         for i in range(N)]


def idx(i):
    return i if i < N else 2 * N - 1 - i


def norm(d):
    lo, hi = np.percentile(d, [2, 98])
    return np.clip((d - lo) / max(hi - lo, 1e-6), 0, 1).astype(np.float32)


def load(run):
    raw = np.fromfile(f"{out}/{run}/depth_{EW}x{EH}.u8", np.uint8).reshape(-1, EH, EW)
    return np.stack([norm(d.astype(np.float32)) for d in raw])


def flicker(D):
    raw, fit = [], []
    heat = np.zeros((EH, EW), np.float64)
    count = np.zeros((EH, EW), np.float64)
    border = np.zeros((EH, EW), bool)
    border[8:-8, 8:-8] = True
    for t in range(1, len(D)):
        a, b = idx(t - 1), idx(t)
        M = (S @ A[b] @ np.linalg.inv(A[a]) @ np.linalg.inv(S))[:2]
        w = cv2.warpAffine(D[t], M, (EW, EH), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderValue=np.nan)
        mt = cv2.warpAffine(masks[b].astype(np.uint8), M, (EW, EH),
                            flags=cv2.INTER_NEAREST | cv2.WARP_INVERSE_MAP, borderValue=1) > 0
        valid = border & ~masks[a] & ~mt & np.isfinite(w)
        diff = np.abs(w - D[t - 1])
        heat[valid] += diff[valid]
        count[valid] += 1
        x, y = w[valid], D[t - 1][valid]
        raw.append(np.mean(np.abs(x - y)))
        X = np.stack([x, np.ones_like(x)], 1)
        k = np.linalg.lstsq(X, y, rcond=None)[0]
        fit.append(np.mean(np.abs(X @ k - y)))
    return 100 * np.mean(raw), 100 * np.mean(fit), 100 * np.percentile(raw, 90), heat / np.maximum(count, 1)


def render_times(run):
    with open(f"{out}/{run}/frames.csv") as f:
        rows = list(csv.DictReader(f))
    ms = np.array([float(r["render_ms"]) for r in rows])
    return ms, [int(r["model"]) for r in rows]


runs = {r: load(r) for r in ("standard", "stable", "switch")}
heats = {}
ms, _ = render_times("none")
print(f"control, filter off: render thread median {np.median(ms):.2f} ms, p99 {np.percentile(ms, 99):.2f}, "
      f"max {ms.max():.2f}, {int((ms > 50).sum())} frames over 50 ms")
print(f"{'run':10s} {'flick raw%':>10s} {'flick fit%':>10s} {'raw p90%':>9s} {'render med':>10s} "
      f"{'p99':>6s} {'max ms':>7s} {'>50ms':>6s}")
for r, D in runs.items():
    raw, fit, p90, heat = flicker(D)
    heats[r] = heat
    ms, _ = render_times(r)
    print(f"{r:10s} {raw:10.2f} {fit:10.2f} {p90:9.2f} {np.median(ms):10.2f} {np.percentile(ms, 99):6.2f} "
          f"{ms.max():7.2f} {int((ms > 50).sum()):6d}")

# Lag of the switching run against the two fixed runs.
small = {r: np.stack([cv2.resize(d, (160, 90), interpolation=cv2.INTER_AREA) for d in D]) for r, D in runs.items()}
_, models = render_times("switch")
lags, refs = [], []
for t in range(len(small["switch"])):
    best = (1e9, 0, "")
    for r in ("standard", "stable"):
        for L in range(0, min(20, t) + 1):
            e = np.mean(np.abs(small["switch"][t] - small[r][t - L]))
            if e < best[0]:
                best = (e, L, r)
    lags.append(best[1])
    refs.append(best[2])
lags = np.array(lags)
print(f"switch run: lag median {np.median(lags):.0f} frames, p95 {np.percentile(lags, 95):.0f}, max {lags.max()} "
      f"(frame {int(lags.argmax())})")
changes = [t for t in range(1, len(models)) if models[t] != models[t - 1]]
for t in changes:
    window = refs[t:t + 15]
    follow = next((k for k, r in enumerate(window) if r == ("stable" if models[t] else "standard")), None)
    print(f"  switch to {'Stable' if models[t] else 'Standard':8s} at frame {t:3d}: looks like the "
          f"{'new' if follow is not None else 'old'} model after "
          f"{follow if follow is not None else '>15'} frames, max lag in the next 15 frames {lags[t:t + 15].max()}")

# Pictures.
for t in (45, 135):
    img = cv2.resize(cv2.imread(f"{seq}/f{idx(t):03d}.png"), (EW, EH), interpolation=cv2.INTER_AREA)
    tiles = [img]
    for r in ("standard", "stable"):
        c = cv2.applyColorMap((runs[r][t] * 255).astype(np.uint8), cv2.COLORMAP_INFERNO)
        cv2.putText(c, r, (10, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
        tiles.append(c)
    cv2.putText(tiles[0], f"input, frame {t}", (10, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
    cv2.imwrite(f"{out}/compare_f{t:03d}.png", np.hstack(tiles))
top = max(np.percentile(heats["standard"], 99), 1e-6)
tiles = []
for r in ("standard", "stable"):
    h = cv2.applyColorMap((np.clip(heats[r] / top, 0, 1) * 255).astype(np.uint8), cv2.COLORMAP_INFERNO)
    cv2.putText(h, f"{r}: mean frame to frame change", (10, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.7, (255, 255, 255), 2)
    tiles.append(h)
cv2.imwrite(f"{out}/flicker_map.png", np.hstack(tiles))
print("PNGs in", out)
