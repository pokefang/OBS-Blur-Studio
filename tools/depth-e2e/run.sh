#!/bin/bash
# Runs Depth Blur, or Depth Key, through libobs without the OBS app.
#
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir key [sequence_dir]
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir models sequence_dir
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir lag lag_sequence_dir
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir person still|lag|contain|align [seq_dir]
#
# E2E_MODEL=stable runs the first two on the Stable depth model. The third
# compares Standard and Stable and switches between them; then run
#   python3 tools/depth-e2e/model-compare.py sequence_dir out_dir
# for flicker and lag (needs numpy and opencv, tools/depth-quality). The
# fourth measures how far depth (what Depth Key cuts with) trails a moving subject on a
# tools/depth-quality/make_lag_seq.py sequence; then run
#   python3 tools/depth-e2e/lag-measure.py lag_sequence_dir out_dir
#
# The sequence is a folder of f000.png, f001.png, ... (for example from
# tools/depth-quality/make_seq.py). The person tests are in person-e2e.m. See e2e.m, key-e2e.m,
# model-e2e.m, lag-e2e.m and person-e2e.m for what each test saves and prints.
#
# Needs /Applications/OBS.app and an obs-studio checkout for headers:
#   OBS_SOURCE_DIR=/path/to/obs-studio (default ~/src/obs-studio)
set -euo pipefail

PLUGIN="$(cd "${1:?plugin bundle}" && pwd)"
IMAGE="${2:?image}"
OUT="${3:?output folder}"
shift 3
PROG=e2e
case "${1:-}" in
  key) PROG=key-e2e; shift ;;
  models) PROG=model-e2e; shift ;;
  lag) PROG=lag-e2e; shift ;;
  person) PROG=person-e2e; shift ;;
esac
OBS="${OBS_SOURCE_DIR:-$HOME/src/obs-studio}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
FW=/Applications/OBS.app/Contents/Frameworks
mkdir -p "$OUT"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

cp "$ROOT/cmake/obsconfig.h.in" "$WORK/obsconfig.h"
clang -fobjc-arc -Wall -Wextra -Wno-unused-parameter \
  -I"$OBS/libobs" -I"$WORK" -I"$(brew --prefix simde)/include" \
  "$HERE/$PROG.m" -F"$FW" -framework libobs -framework Foundation -framework ImageIO -framework CoreGraphics \
  -Wl,-rpath,"$FW" -o "$WORK/$PROG"
"$WORK/$PROG" "$PLUGIN" "$IMAGE" "$OUT" ${1+"$@"}
