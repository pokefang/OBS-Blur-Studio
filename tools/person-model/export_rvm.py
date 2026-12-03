# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Exports RobustVideoMatting (MobileNetV3) to a Core ML ML Program, fp16.
#   python export_rvm.py rvm_repo_dir rvm_mobilenetv3.pth W H ratio out.mlpackage
# ratio < 1: full size in, RVM's own deep guided filter, full size alpha out.
# ratio = 1: W x H in and out, no refiner (for a low res model whose alpha we
# refine ourselves; what Power Key uses, at 512x288). Outputs only pha
# (0..255 grayscale) and the four recurrent states.
#
# RVM is GPL-3.0. Its own export script stamps "Apache License 2.0" into the
# model metadata, which is wrong, so this one writes GPL-3.0.
import sys
sys.path.insert(0, sys.argv[1])
import torch, coremltools as ct, torch.hub
sys.modules["torchvision.models.utils"] = torch.hub  # old torchvision name, used by RVM
from model import MattingNetwork
ckpt, W, H, ratio, out = sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), float(sys.argv[5]), sys.argv[6]

class Wrap(MattingNetwork):
    def forward(self, src, r1, r2, r3, r4):
        fgr, pha, r1, r2, r3, r4 = super().forward(src, r1, r2, r3, r4, ratio)
        return pha.mul(255), r1, r2, r3, r4

m = Wrap("mobilenetv3", "deep_guided_filter").eval()
m.load_state_dict(torch.load(ckpt, map_location="cpu", weights_only=True), strict=False)
src = torch.zeros(1, 3, H, W)
with torch.no_grad():
    _, r1, r2, r3, r4 = m(src, None, None, None, None)
    # zero states give the same result as None on the first frame
    tr = torch.jit.trace(m, (src, torch.zeros_like(r1), torch.zeros_like(r2), torch.zeros_like(r3), torch.zeros_like(r4)))
mlm = ct.convert(
    tr,
    inputs=[ct.ImageType(name="src", shape=src.shape, scale=1 / 255)] +
           [ct.TensorType(name=f"r{i}i", shape=r.shape) for i, r in enumerate((r1, r2, r3, r4), 1)],
    outputs=[ct.ImageType(name="pha", color_layout=ct.colorlayout.GRAYSCALE)] +
            [ct.TensorType(name=f"r{i}o") for i in range(1, 5)],
    convert_to="mlprogram", compute_precision=ct.precision.FLOAT16,
    minimum_deployment_target=ct.target.macOS13)
mlm.author = "Shanchuan Lin et al. (RobustVideoMatting), converted locally"
mlm.license = "GPL-3.0"
mlm.short_description = ("RobustVideoMatting MobileNetV3, %dx%d, no refiner. Recurrent: feed r1o..r4o back as "
                         "r1i..r4i on the next frame; zeros start a new sequence." % (W, H))
mlm.version = "1.0.0"
mlm.save(out)
print("saved", out, [tuple(r.shape) for r in (r1, r2, r3, r4)])
