# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Scores Power Key mattes on a make_contain_seq.py sequence.
#   python contain-measure.py seqdir resdir [resdir ...] [--sheet out.png]
# --sheet also saves a contact sheet: for each distractor, a frame with it
# far off, touching the person and moving away, then each run's matte.
# Each resdir holds masks_640x360.u8 (tools/headless-test/headless-test.m contain).
# All at 640x360, matte 0..1. Columns, per distractor:
#   far      mean matte on the distractor while it is well away from the
#            person (gap > 80 px at 1280): what should be gone
#   near     the same while it moves in, touches and moves out (gap <= 80)
#   outside  mean matte outside the person's true outline grown by 16 px,
#            whole frame, all frames (x1000)
#   person   mean matte inside the person's outline shrunk by 8 px (1 is
#            whole), and its worst frame
#   pop      largest frame to frame jump of the matte summed over the
#            distractor, in percent of the distractor's area: a pop shows
#            as a big jump, a fade as several small ones
import sys, json
import numpy as np, cv2

args = sys.argv[1:]
sheet = None
if "--sheet" in args:
    i = args.index("--sheet")
    sheet = args[i + 1]
    del args[i:i + 2]
seq, runs = args[0], args[1:]
meta = json.load(open(f"{seq}/meta.json"))
F = meta["frames"]
N = len(F)
W, H = 640, 360


def load(p):
    return cv2.resize(cv2.imread(p, 0), (W, H), interpolation=cv2.INTER_AREA).astype(np.float32) / 255


subj = np.stack([load(f"{seq}/m{i:03d}.png") for i in range(N)])
dist = np.stack([load(f"{seq}/d{i:03d}.png") for i in range(N)])
k = lambda r: cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * r + 1, 2 * r + 1))
grown = np.stack([cv2.dilate((s > 0.05).astype(np.uint8), k(8)) for s in subj]).astype(bool)
core = np.stack([cv2.erode((s > 0.5).astype(np.uint8), k(4)) for s in subj]).astype(bool)
dreg = (dist > 0.5) & ~grown

print(f"{'run':16s} {'kind':10s} {'far':>6s} {'near':>6s} {'outside':>8s} {'person':>7s} {'worst':>6s} {'pop%':>6s}")
for d in runs:
    M = np.fromfile(f"{d}/masks_{W}x{H}.u8", np.uint8).reshape(-1, H, W).astype(np.float32)[:N] / 255
    name = d.rstrip("/").split("/")[-1]
    for kind in ("lookalike", "patch"):
        idx = [i for i in range(N) if F[i]["kind"] == kind]
        far = [M[i][dreg[i]].mean() for i in idx if F[i]["gap"] > 80 and dreg[i].any()]
        near = [M[i][dreg[i]].mean() for i in idx if F[i]["gap"] <= 80 and dreg[i].any()]
        outside = np.mean([M[i][~grown[i]].mean() for i in idx]) * 1000
        person = [M[i][core[i]].mean() for i in idx]
        sums = [M[i][dreg[i]].sum() / max(dreg[i].sum(), 1) for i in idx]
        pop = max(abs(sums[j] - sums[j - 1]) for j in range(1, len(sums))) * 100
        print(f"{name:16s} {kind:10s} {np.mean(far):6.3f} {np.mean(near):6.3f} {outside:8.1f} "
              f"{np.mean(person):7.3f} {np.min(person):6.3f} {pop:6.1f}")

if sheet:
    pick = []
    for kind in ("lookalike", "patch"):
        idx = [i for i in range(N) if F[i]["kind"] == kind]
        for phase in ("in", "touch", "out"):
            ph = [i for i in idx if F[i]["phase"] == phase]
            pick.append(ph[len(ph) // 2])
    rows = []
    for i in pick:
        row = [cv2.resize(cv2.imread(f"{seq}/f{i:03d}.png"), (W, H))]
        cv2.putText(row[0], f"frame {i} {F[i]['kind']} {F[i]['phase']}", (8, 24), 0, 0.6, (0, 255, 255), 2)
        for d in runs:
            m = np.fromfile(f"{d}/masks_{W}x{H}.u8", np.uint8).reshape(-1, H, W)[i]
            t = cv2.cvtColor(m, cv2.COLOR_GRAY2BGR)
            cv2.putText(t, d.rstrip("/").split("/")[-1], (8, 24), 0, 0.6, (0, 255, 255), 2)
            row.append(t)
        rows.append(np.hstack(row))
    cv2.imwrite(sheet, cv2.resize(np.vstack(rows), None, fx=0.5, fy=0.5, interpolation=cv2.INTER_AREA))
    print("saved", sheet)
