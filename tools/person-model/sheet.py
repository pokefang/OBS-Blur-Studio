# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Side by side per candidate: matte | result over solid colour | zoom of result.
# python sheet.py image.png out.png zoom_x,zoom_y,zoom_w name=matte.png ...
import sys, cv2, numpy as np
img = cv2.imread(sys.argv[1]).astype(np.float32)
out = sys.argv[2]
zx, zy, zw = (int(v) for v in sys.argv[3].split(","))
H, W = img.shape[:2]
zh = zw * H // W
col = np.array([60, 200, 60], np.float32)  # BGR green
rows = []
for spec in sys.argv[4:]:
    name, path = spec.split("=")
    a = cv2.imread(path, 0).astype(np.float32)[..., None] / 255.0
    comp = img * a + col * (1 - a)
    m3 = np.repeat(a * 255, 3, axis=2)
    z = cv2.resize(comp[zy:zy + zh, zx:zx + zw], (W, H), interpolation=cv2.INTER_NEAREST)
    zm = cv2.resize(m3[zy:zy + zh, zx:zx + zw], (W, H), interpolation=cv2.INTER_NEAREST)
    row = np.concatenate([m3, comp, zm, z], axis=1)
    row = cv2.resize(row, (row.shape[1] // 2, row.shape[0] // 2), interpolation=cv2.INTER_AREA)
    cv2.putText(row, name, (12, 32), cv2.FONT_HERSHEY_SIMPLEX, 0.9, (0, 0, 255), 2)
    rows.append(row)
cv2.imwrite(out, np.concatenate(rows, axis=0).clip(0, 255).astype(np.uint8))
