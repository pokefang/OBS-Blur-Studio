#!/bin/bash
# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the Power Key model on this Mac: RobustVideoMatting MobileNetV3,
# converted to a Core ML ML Program at 512x288 with no refiner, fp16, saved
# as models/RobustVideoMattingMNV3F16.mlpackage (git ignores models/). Run
# CMake again and rebuild to bundle it, and the Power Key filter works.
#
#   tools/fetch-person-model.sh
#
# Nothing converted is downloaded or uploaded: this script fetches the
# original source and weights from the RobustVideoMatting authors and
# converts them locally (tools/person-model/export_rvm.py).
#   Source:  github.com/PeterL1n/RobustVideoMatting at b485090 (coreml branch)
#   Weights: rvm_mobilenetv3.pth from the official v1.0.0 release (15 MB)
# Both are GPL-3.0, which is why the plugin is GPL-3.0-or-later. Both are
# checked by SHA-256.
#
# The conversion needs Python 3.9 to 3.12 with torch, torchvision and
# coremltools. The first run makes a virtual environment in
# models/.venv-stable (about 1 GB, packages from
# tools/person-model/requirements.txt). The folder name is kept from earlier
# versions, so an existing one is reused. To use a Python you have instead:
#   PY=/path/to/python tools/fetch-person-model.sh
# To reuse files you already have (they are still checked):
#   RVM_WEIGHTS=/path/rvm_mobilenetv3.pth RVM_SRC=/path/RobustVideoMatting
# Converting takes under a minute.
set -euo pipefail

SRC_REV=b4850905347f4fcc588b5f7ed7cbfd34ae206436
SRC_URL="https://github.com/PeterL1n/RobustVideoMatting/archive/$SRC_REV.tar.gz"
# SHA-256 of `shasum -a 256` over model/*.py, sorted.
SRC_TREE_SHA=8f3d0384c938729118dde75f0543391442ee9a43029236f7a09e8a659bef9141
WEIGHTS_URL="https://github.com/PeterL1n/RobustVideoMatting/releases/download/v1.0.0/rvm_mobilenetv3.pth"
WEIGHTS_SHA=3c7c1d92033f7c38d6577c481d13a195d7d80a159b960f4f3119ac7b534cf4f8
WIDTH=512
HEIGHT=288

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG=RobustVideoMattingMNV3F16.mlpackage
DEST="$ROOT/models/$PKG"

if [ -f "$DEST/Data/com.apple.CoreML/weights/weight.bin" ]; then
  echo "Already there: $DEST"
  exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# Weights.
WEIGHTS="$TMP/rvm_mobilenetv3.pth"
if [ -n "${RVM_WEIGHTS:-}" ]; then
  cp "$RVM_WEIGHTS" "$WEIGHTS"
else
  curl -fL --retry 3 -o "$WEIGHTS" "$WEIGHTS_URL"
fi
echo "$WEIGHTS_SHA  $WEIGHTS" | shasum -a 256 -c -

# Source.
if [ -n "${RVM_SRC:-}" ]; then
  SRC="$(cd "$RVM_SRC" && pwd)"
else
  mkdir "$TMP/src"
  curl -fL --retry 3 -o "$TMP/src.tar.gz" "$SRC_URL"
  tar -xzf "$TMP/src.tar.gz" -C "$TMP/src"
  SRC="$TMP/src/RobustVideoMatting-$SRC_REV"
fi
tree_sha="$(cd "$SRC" && find model -name '*.py' | LC_ALL=C sort | xargs shasum -a 256 | shasum -a 256 | cut -d' ' -f1)"
if [ "$tree_sha" != "$SRC_TREE_SHA" ]; then
  echo "The RobustVideoMatting source in $SRC is not the pinned version ($SRC_REV)." >&2
  exit 1
fi

# Python.
if [ -z "${PY:-}" ]; then
  VENV="$ROOT/models/.venv-stable"
  if [ ! -x "$VENV/bin/python" ]; then
    mkdir -p "$ROOT/models"
    python3 -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --upgrade pip
    "$VENV/bin/python" -m pip install --quiet -r "$ROOT/tools/person-model/requirements.txt"
  fi
  PY="$VENV/bin/python"
fi

# Convert. Run from the temporary folder, so nothing in the current folder
# is imported by accident.
(cd "$TMP" && "$PY" -W ignore "$ROOT/tools/person-model/export_rvm.py" "$SRC" "$WEIGHTS" "$WIDTH" "$HEIGHT" 1 \
  "$TMP/$PKG")

mkdir -p "$ROOT/models"
rm -rf "$DEST"
mv "$TMP/$PKG" "$DEST"
echo "Saved $DEST. Run cmake again (cmake -S . -B build ...) and rebuild to bundle it."
