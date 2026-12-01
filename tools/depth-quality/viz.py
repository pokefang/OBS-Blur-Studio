# Side by side depth PNGs: for each frame index, the input then each model's
# normalized depth (near = bright), at the 640x360 eval grid.
#   python viz.py seqdir evaldir outdir frame[,frame] name1 name2 ...
import sys, os
import numpy as np
import cv2

seq, ev, out, frames, names = sys.argv[1], sys.argv[2], sys.argv[3], [int(x) for x in sys.argv[4].split(",")], sys.argv[5:]
os.makedirs(out, exist_ok=True)
for t in frames:
    tiles = []
    img = cv2.resize(cv2.imread(f"{seq}/f{t:03d}.png"), (640, 360), interpolation=cv2.INTER_AREA)
    cv2.putText(img, f"input frame {t}", (10, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
    tiles.append(img)
    for n in names:
        D = np.load(f"{ev}/{n}_eval.npy")[t]
        c = cv2.applyColorMap((D * 255).astype(np.uint8), cv2.COLORMAP_INFERNO)
        cv2.putText(c, n, (10, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (255, 255, 255), 2)
        tiles.append(c)
        cv2.imwrite(f"{out}/{n}_f{t:03d}.png", np.hstack([img, c]))
    if len(tiles) % 2:
        tiles.append(np.zeros_like(img))
    grid = np.vstack([np.hstack(tiles[i:i + 2]) for i in range(0, len(tiles), 2)])
    cv2.imwrite(f"{out}/compare_f{t:03d}.png", grid)
print("ok")
