# Converts Video Depth Anything Small (Apache-2.0) to a stateless Core ML
# "streaming step": one image plus 8 cached temporal hidden states (31 past
# frames each) in, relative inverse depth plus this frame's 8 hidden states
# out. The host keeps the ring of past states, as run_streaming.py does.
#   python convert_vda.py <repo_dir> <vits.pth> <W> <H> <out.mlpackage>
# <repo_dir>: github.com/DepthAnything/Video-Depth-Anything (Apache-2.0),
# tested at commit 4f5ae23. Needs torchvision and easydict as well.
# <vits.pth>: huggingface.co/depth-anything/Video-Depth-Anything-Small.
# Only the Small weights are Apache-2.0; Base and Large are CC-BY-NC-4.0.
# The first Neural Engine load of the result compiles for a long time.
import sys
import numpy as np
import torch
import coremltools as ct

repo, ckpt, W, H, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), sys.argv[5]
sys.path.insert(0, repo)
from video_depth_anything.video_depth_stream import VideoDepthAnything  # noqa: E402

CACHE = 31
m = VideoDepthAnything(encoder="vits", features=64, out_channels=[48, 96, 192, 384])
m.load_state_dict(torch.load(ckpt, map_location="cpu"), strict=True)
m.eval()

# Bake the bicubic position embedding resize for this fixed size.
pt = m.pretrained
with torch.no_grad():
    n = (H // 14) * (W // 14)
    _pos = pt.interpolate_pos_encoding(torch.zeros(1, n + 1, pt.embed_dim), H, W).detach().clone()
pt.interpolate_pos_encoding = lambda x, w, h: _pos

mean = torch.tensor([0.485, 0.456, 0.406]).view(1, 3, 1, 1)
std = torch.tensor([0.229, 0.224, 0.225]).view(1, 3, 1, 1)

# Shapes of the hidden states, from one uncached frame.
with torch.no_grad():
    x0 = torch.rand(1, 1, 3, H, W)
    d0, hs = m.forward_depth(m.forward_features(x0), x0.shape)
shapes = [tuple(h.shape) for h in hs]
print("hidden state shapes", shapes)


class Step(torch.nn.Module):
    def __init__(self, m):
        super().__init__()
        self.m = m

    def forward(self, img, c0, c1, c2, c3, c4, c5, c6, c7):
        x = ((img / 255.0 - mean) / std).unsqueeze(1)
        feats = self.m.forward_features(x)
        depth, new = self.m.forward_depth(feats, x.shape, [c0, c1, c2, c3, c4, c5, c6, c7])
        return (depth,) + tuple(new)


step = Step(m).eval()
caches = [torch.randn(s[0], CACHE, s[2]) * 0.5 for s in shapes]
img = torch.rand(1, 3, H, W) * 255
with torch.no_grad():
    traced = torch.jit.trace(step, (img, *caches))

inputs = [ct.ImageType(name="image", shape=(1, 3, H, W), color_layout=ct.colorlayout.RGB)]
inputs += [ct.TensorType(name=f"c{i}", shape=caches[i].shape, dtype=np.float16) for i in range(8)]
outputs = [ct.TensorType(name="depth", dtype=np.float16)]
outputs += [ct.TensorType(name=f"h{i}", dtype=np.float16) for i in range(8)]
ml = ct.convert(traced, inputs=inputs, outputs=outputs, compute_precision=ct.precision.FLOAT16,
                minimum_deployment_target=ct.target.macOS14, convert_to="mlprogram", skip_model_load=True)
ml.short_description = f"Video Depth Anything Small streaming step, {W}x{H}, fp16"
ml.save(out)
print("saved", out)
