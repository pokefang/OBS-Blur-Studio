# Converts Depth Anything V2 Small (Apache-2.0 HF weights) to Core ML at a
# fixed input size, image in (RGB) and grayscale fp16 image out, matching the
# interface of Apple's package so the plugin's depth-model.m loads it as is.
#   python convert_dav2.py <hf_dir> <width> <height> <out.mlpackage>
import sys
import numpy as np
import torch
import coremltools as ct
from transformers import DepthAnythingForDepthEstimation

src, W, H, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
assert W % 14 == 0 and H % 14 == 0

model = DepthAnythingForDepthEstimation.from_pretrained(src).eval()

# The input size is fixed, so bake the bicubic position embedding resize into
# a constant (coremltools has no bicubic upsample op).
emb = model.backbone.embeddings
with torch.no_grad():
    n = (H // 14) * (W // 14)
    _fixed = emb.interpolate_pos_encoding(torch.zeros(1, n + 1, 384), H, W).detach().clone()
emb.interpolate_pos_encoding = lambda e, h, w: _fixed


class Wrap(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m
        self.register_buffer("mean", torch.tensor([0.485, 0.456, 0.406]).view(1, 3, 1, 1))
        self.register_buffer("std", torch.tensor([0.229, 0.224, 0.225]).view(1, 3, 1, 1))

    def forward(self, x):  # x: 0..255 RGB
        x = (x / 255.0 - self.mean) / self.std
        d = self.m(pixel_values=x).predicted_depth  # (1, H, W)
        return d.unsqueeze(1)


w = Wrap(model).eval()
ex = torch.rand(1, 3, H, W) * 255
with torch.no_grad():
    traced = torch.jit.trace(w, ex)
    ref = w(ex).numpy()

ml = ct.convert(
    traced,
    inputs=[ct.ImageType(name="image", shape=(1, 3, H, W), color_layout=ct.colorlayout.RGB)],
    outputs=[ct.ImageType(name="depth", color_layout=ct.colorlayout.GRAYSCALE_FLOAT16)],
    compute_precision=ct.precision.FLOAT16,
    minimum_deployment_target=ct.target.macOS13,
    convert_to="mlprogram",
)
ml.short_description = f"Depth Anything V2 Small, {W}x{H}, fp16 (Apache-2.0 weights)"
ml.save(out)
print("saved", out, "torch out range", float(ref.min()), float(ref.max()))
