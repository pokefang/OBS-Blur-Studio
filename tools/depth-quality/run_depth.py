# Runs one Core ML depth model over the sequence and saves relative inverse
# depth (larger = nearer) at the model's output size, one array per frame.
#   python run_depth.py model.mlpackage seqdir out.npy [ane|gpu|all] [far]
# `far` means the model outputs depth (larger = farther); it is inverted.
import sys, glob
import numpy as np
import coremltools as ct
from PIL import Image

path, seq, out = sys.argv[1], sys.argv[2], sys.argv[3]
units = {"ane": ct.ComputeUnit.CPU_AND_NE, "gpu": ct.ComputeUnit.CPU_AND_GPU,
         "all": ct.ComputeUnit.ALL}[sys.argv[4] if len(sys.argv) > 4 else "ane"]
far = len(sys.argv) > 5 and sys.argv[5] == "far"
m = ct.models.MLModel(path, compute_units=units)
spec = m.get_spec()
inp = spec.description.input[0]
W, H = inp.type.imageType.width, inp.type.imageType.height
oname = "depth"
res = []
for f in sorted(glob.glob(f"{seq}/f*.png")):
    im = Image.open(f).convert("RGB").resize((W, H), Image.BILINEAR)  # stretch, like the plugin
    o = m.predict({inp.name: im})[oname]
    d = np.array(o, dtype=np.float32).squeeze()
    if far:
        d = 1.0 / np.maximum(d, 1e-3)
    res.append(d)
np.save(out, np.stack(res))
print(out, np.stack(res).shape, float(np.min(res)), float(np.max(res)))
