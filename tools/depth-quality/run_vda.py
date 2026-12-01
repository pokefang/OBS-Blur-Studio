# Runs the Core ML VDA streaming step over the sequence, keeping the cache
# exactly like video_depth_stream.py (anchor frame 0 kept, window of 31).
#   python run_vda.py model.mlpackage seqdir out.npy [ane|gpu]
import sys, glob, time
import numpy as np
import coremltools as ct
from PIL import Image

path, seq, out = sys.argv[1], sys.argv[2], sys.argv[3]
units = {"ane": ct.ComputeUnit.CPU_AND_NE, "gpu": ct.ComputeUnit.CPU_AND_GPU}[sys.argv[4] if len(sys.argv) > 4 else "ane"]
m = ct.models.MLModel(path, compute_units=units)
spec = m.get_spec()
W, H = spec.description.input[0].type.imageType.width, spec.description.input[0].type.imageType.height
cshape = {i.name: tuple(i.type.multiArrayType.shape) for i in spec.description.input[1:]}
INFER_LEN, GAP = 32, 41


def step(im, caches):
    feed = {"image": im}
    feed.update({f"c{i}": caches[i].astype(np.float16) for i in range(8)})
    r = m.predict(feed)
    return np.array(r["depth"], np.float32).squeeze(), [np.array(r[f"h{i}"], np.float16) for i in range(8)]


frame_cache, frame_ids, res, times = [], [], [], []
for idx, f in enumerate(sorted(glob.glob(f"{seq}/f*.png"))):
    im = Image.open(f).convert("RGB").resize((W, H), Image.BILINEAR)
    t0 = time.time()
    if idx == 0:
        zero = [np.zeros(cshape[f"c{i}"], np.float16) for i in range(8)]
        _, h = step(im, zero)
        warm = [np.repeat(h[i], 31, axis=1) for i in range(8)]
        d, h = step(im, warm)
        frame_cache = [h] * INFER_LEN
        frame_ids = [0] * (INFER_LEN - 1)
    else:
        cur = frame_cache[0:2] + frame_cache[-INFER_LEN + 3:]
        caches = [np.concatenate([c[i] for c in cur], axis=1) for i in range(8)]
        d, h = step(im, caches)
        frame_cache.append(h)
    frame_ids.append(idx)
    if idx + INFER_LEN > GAP + 1:
        del frame_ids[1]
        del frame_cache[1]
    times.append(time.time() - t0)
    res.append(d)
np.save(out, np.stack(res))
print(out, np.stack(res).shape, "python step ms median", 1000 * np.median(times[2:]))
