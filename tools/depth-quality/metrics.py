# Flicker and edge metrics for depth sequences from run_depth.py.
#   python metrics.py seqdir outdir name1.npy name2.npy ...
#
# Every map is resized to a 640x360 eval grid (bilinear, like a plain
# upsample in the plugin) and normalized per frame to its own 2nd..98th
# percentile range, so all models share one 0..1 scale.
#
# Flicker (static regions only, after undoing the known camera motion):
#   warp frame t's depth into frame t-1 using the known affines, mask out
#   the moving cutout (dilated 24 px, in both frames) and an 8 px border,
#   then
#   - raw:  mean |D_t - D_t-1| of the per frame normalized maps. This is what
#           the blur would see with no temporal smoothing.
#   - fit:  same after a least squares scale and shift fit of D_t to D_t-1,
#           so it measures only local (non global) wobble.
#   Reported in percent of the normalized depth range. Lower is better.
#   A no-model control (the frame's own luminance through the same warp)
#   gives the floor set by resampling alone.
# Edges (every 5th frame, cutout area included):
#   - align: of the 5% of pixels with the largest depth gradient, the share
#            within 2 px of a Canny edge of the image. Higher is better.
#   - peak:  mean depth gradient over its top 1% pixels, in normalized depth
#            per eval pixel x100. Higher means crisper depth steps.
import sys, os, json
import numpy as np
import cv2

seq, outdir, files = sys.argv[1], sys.argv[2], sys.argv[3:]
os.makedirs(outdir, exist_ok=True)
meta = json.load(open(f"{seq}/meta.json"))
FW, FH = meta["size"]
EW, EH = 640, 360
s = EW / FW
A = [np.vstack([np.array(a), [0, 0, 1]]) for a in meta["affine_base_to_frame"]]
S = np.diag([s, s, 1.0])
N = len(A)

masks = [cv2.resize(cv2.imread(f"{seq}/m{i:03d}.png", 0), (EW, EH)) > 8 for i in range(N)]
ker = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (49, 49))
masks_d = [cv2.dilate(m.astype(np.uint8), ker) > 0 for m in masks]
grays = [cv2.cvtColor(cv2.resize(cv2.imread(f"{seq}/f{i:03d}.png"), (EW, EH), interpolation=cv2.INTER_AREA),
                      cv2.COLOR_BGR2GRAY) for i in range(N)]
edges = [cv2.Canny(cv2.GaussianBlur(g, (0, 0), 1.0), 40, 100) > 0 for g in grays]
near_edge = [cv2.dilate(e.astype(np.uint8), cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (5, 5))) > 0 for e in edges]


def norm(d):
    lo, hi = np.percentile(d, [2, 98])
    return np.clip((d - lo) / max(hi - lo, 1e-6), 0, 1).astype(np.float32)


def flicker(D):
    raw, fit = [], []
    border = np.zeros((EH, EW), bool)
    border[8:-8, 8:-8] = True
    for t in range(1, N):
        # eval(t-1) -> eval(t): S A_t A_{t-1}^-1 S^-1
        M = (S @ A[t] @ np.linalg.inv(A[t - 1]) @ np.linalg.inv(S))[:2]
        w = cv2.warpAffine(D[t], M, (EW, EH), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP, borderValue=np.nan)
        mt = cv2.warpAffine(masks_d[t].astype(np.uint8), M, (EW, EH), flags=cv2.INTER_NEAREST | cv2.WARP_INVERSE_MAP, borderValue=1) > 0
        valid = border & ~masks_d[t - 1] & ~mt & np.isfinite(w)
        a, b = w[valid], D[t - 1][valid]
        raw.append(np.mean(np.abs(a - b)))
        X = np.stack([a, np.ones_like(a)], 1)
        k = np.linalg.lstsq(X, b, rcond=None)[0]
        fit.append(np.mean(np.abs(X @ k - b)))
    return 100 * np.mean(raw), 100 * np.mean(fit), 100 * np.percentile(raw, 90)


def edge_metrics(D):
    al, pk = [], []
    for t in range(0, N, 5):
        gx = cv2.Sobel(D[t], cv2.CV_32F, 1, 0, ksize=3) / 8
        gy = cv2.Sobel(D[t], cv2.CV_32F, 0, 1, ksize=3) / 8
        g = np.hypot(gx, gy)[4:-4, 4:-4]
        ne = near_edge[t][4:-4, 4:-4]
        th = np.percentile(g, 95)
        al.append(np.mean(ne[g >= th]))
        pk.append(np.mean(g[g >= np.percentile(g, 99)]))
    return 100 * np.mean(al), 100 * np.mean(pk)


rows = []
# Control: luminance through the same pipeline (no model) sets the floor.
G = np.stack([norm(g.astype(np.float32)) for g in grays])
r, f, p = flicker(G)
rows.append(("control: image luminance", r, f, p, float("nan"), float("nan")))
for fn in files:
    name = os.path.basename(fn).replace(".npy", "")
    raw = np.load(fn)
    D = np.stack([norm(cv2.resize(d.astype(np.float32), (EW, EH), interpolation=cv2.INTER_LINEAR)) for d in raw])
    r, f, p = flicker(D)
    al, pk = edge_metrics(D)
    rows.append((name, r, f, p, al, pk))
    np.save(f"{outdir}/{name}_eval.npy", D)

print(f"{'model':32s} {'flick raw%':>10s} {'flick fit%':>10s} {'raw p90%':>9s} {'edge align%':>11s} {'edge peak':>9s}")
for n, r, f, p, al, pk in rows:
    print(f"{n:32s} {r:10.2f} {f:10.2f} {p:9.2f} {al:11.1f} {pk:9.2f}")
