#!/bin/bash
# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Person cutout bench: Apple Vision person segmentation (fast, balanced,
# accurate) against RobustVideoMatting on Core ML, for a live key that does
# not trail the subject.
#
#   PY=venv/bin/python tools/person-model/run.sh webcam_still.png out_dir [rvm.mlpackage ...]
#
# 1. Cuts the person out of the still with Vision accurate, inpaints the
#    room and builds a 1280x720 sequence of the person sliding over it
#    (make_person_seq.py): hold, right, hold, left, hold, then a cut to the
#    mirror image. Fresh noise on every frame.
# 2. Times each candidate frame by frame (segbench bench), then plays the
#    sequence at 30 fps with the model on its own thread, the way the
#    plugin's model worker does, with the frame reaching the model one
#    frame late like the plugin's readback (segbench live ... 1).
# 3. Prints lag, flicker and agreement (measure.py; GF=1 adds the guided
#    filter refinements).
#
# RVM models come from export_rvm.py (needs the RVM coreml branch checkout,
# rvm_mobilenetv3.pth from its v1.0.0 release, torch and coremltools; see
# tools/person-model/requirements.txt). RVM is GPL-3.0.
# Python packages: numpy, opencv. Needs Xcode for swiftc.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PY="${PY:-python3}"
STILL="$1"; OUT="$2"; shift 2
mkdir -p "$OUT"
xcrun swiftc -O -swift-version 5 "$HERE/segbench.swift" -o "$OUT/segbench"
"$OUT/segbench" still vision-accurate "$STILL" "$OUT/matte.png"
"$PY" "$HERE/make_person_seq.py" "$STILL" "$OUT/matte.png" "$OUT/seq"
cands=(vision-fast vision-balanced vision-accurate)
for m in "$@"; do cands+=("rvm:$m@ane"); done
for c in "${cands[@]}"; do
  n="$(basename "${c#rvm:}")"; n="${n%%.ml*}"
  "$OUT/segbench" bench "$c" "$OUT/seq" "$OUT/bench/$n"
  "$OUT/segbench" live "$c" "$OUT/seq" "$OUT/live/$n" 1
done
"$PY" "$HERE/measure.py" "$OUT/seq" "$OUT"/bench/* "$OUT"/live/*
