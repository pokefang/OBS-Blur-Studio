#!/bin/bash
# Runs Depth Blur, or Depth Key, through libobs without the OBS app.
#
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir
#   tools/depth-e2e/run.sh /path/to/build/obs-power-blur.plugin image.png out_dir key [sequence_dir]
#
# The sequence is a folder of f000.png, f001.png, ... (for example from
# tools/depth-quality/make_seq.py). See e2e.m and key-e2e.m for what each
# test saves and prints.
#
# Needs /Applications/OBS.app and an obs-studio checkout for headers:
#   OBS_SOURCE_DIR=/path/to/obs-studio (default ~/src/obs-studio)
set -euo pipefail

PLUGIN="$(cd "${1:?plugin bundle}" && pwd)"
IMAGE="${2:?image}"
OUT="${3:?output folder}"
shift 3
PROG=e2e
if [ "${1:-}" = key ]; then PROG=key-e2e; shift; fi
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
