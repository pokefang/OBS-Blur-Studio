#!/bin/bash
# Flicker and edge quality check for Core ML depth models, no camera needed.
# Builds a 90 frame pan, zoom and moving cutout sequence from one still,
# runs each model over it on the Neural Engine, prints a metrics table and
# writes side by side PNGs for frames 0 and 45. See metrics.py for the
# definitions.
#
#   PY=path/to/venv/bin/python tools/depth-quality/run.sh still.png out_dir A.mlpackage [B.mlpackage:far ...]
#
# Append ":far" to a model whose output is depth (larger = farther) rather
# than inverse depth. Python packages: requirements.txt.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PY="${PY:-python3}"
STILL="$1"; OUT="$2"; shift 2
mkdir -p "$OUT/depth"
"$PY" "$HERE/make_seq.py" "$STILL" "$OUT/seq"
names=(); files=()
for spec in "$@"; do
  pkg="${spec%%:far}"; name="$(basename "$pkg" .mlpackage)"
  far=""; [ "$spec" != "$pkg" ] && far="far"
  "$PY" "$HERE/run_depth.py" "$pkg" "$OUT/seq" "$OUT/depth/$name.npy" ane $far
  names+=("$name"); files+=("$OUT/depth/$name.npy")
done
"$PY" "$HERE/metrics.py" "$OUT/seq" "$OUT/eval" "${files[@]}" | tee "$OUT/metrics.txt"
"$PY" "$HERE/viz.py" "$OUT/seq" "$OUT/eval" "$OUT/png" 0,45 "${names[@]}"
echo "PNGs in $OUT/png"
