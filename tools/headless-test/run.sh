#!/bin/bash
# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Loads the plugin into libobs without the OBS app and tests Power Blur and
# Power Key headless.
#
#   tools/headless-test/run.sh /path/to/build/obs-fang-effects.plugin image.png out_dir load|still|lag|contain|align [seq_dir]
#
# See headless-test.m for what each test saves and prints.
#
# Needs /Applications/OBS.app and an obs-studio checkout for headers:
#   OBS_SOURCE_DIR=/path/to/obs-studio (default ~/src/obs-studio)
set -euo pipefail

PLUGIN="$(cd "${1:?plugin bundle}" && pwd)"
IMAGE="${2:?image}"
OUT="${3:?output folder}"
shift 3
# "person" before the mode is still accepted, as earlier versions needed it.
[ "${1:-}" = person ] && shift
PROG=headless-test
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
