# Applies the plugin's depth post step (src/depth-post.c: slow percentile
# range, then per pixel smoothing with a fast path for big jumps) to a depth
# sequence, so flicker can be measured as the blur would see it.
#   python post.py in.npy out.npy [smoothing 0..1, default 0.6 = plugin default]
# Output is "nearness" (1 - the plugin's depth), so larger is still nearer.
import sys
import numpy as np

src, dst = sys.argv[1], sys.argv[2]
smoothing = float(sys.argv[3]) if len(sys.argv) > 3 else 0.6
RANGE_RATE, MOTION_STEP, FAST_RATE, STEP = 0.15, 0.2, 0.75, 4
rate = 1.0 - 0.9 * smoothing
D = np.load(src).astype(np.float32)
out, lo, hi, depth = [], None, None, None
for d in D:
    s = np.sort(d[::STEP, ::STEP].ravel())
    n = len(s)
    l, h = s[int(0.02 * (n - 1) + 0.5)], s[int(0.98 * (n - 1) + 0.5)]
    if lo is None:
        lo, hi = l, h
    else:
        lo += (l - lo) * RANGE_RATE
        hi += (h - hi) * RANGE_RATE
    near = np.clip((d - lo) / max(hi - lo, 1e-6), 0, 1)
    dd = 1 - near
    if depth is None:
        depth = dd
    else:
        diff = dd - depth
        r = np.where((np.abs(diff) > MOTION_STEP) & (rate < FAST_RATE), FAST_RATE, rate)
        depth = depth + diff * r
    out.append(1 - depth)
np.save(dst, np.stack(out).astype(np.float32))
