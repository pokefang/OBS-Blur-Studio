#!/bin/bash
# Builds the Stable depth model on this Mac: Video Depth Anything Small,
# converted to a Core ML streaming step at 518x392, fp16, saved as
# models/VideoDepthAnythingSmallF16.mlpackage (git ignores models/). The
# next build bundles it, and Depth Blur and Depth Key offer "Stable".
#
#   tools/fetch-stable-model.sh
#
# Nothing converted is downloaded or uploaded: this script fetches the
# original source and weights and converts them locally.
#   Source:  github.com/DepthAnything/Video-Depth-Anything at 4f5ae23 (8 MB)
#   Weights: huggingface.co/depth-anything/Video-Depth-Anything-Small (116 MB)
# Both are Apache-2.0. Only the Small weights are; Base and Large are
# CC-BY-NC-4.0, so do not swap them in. Both are checked by SHA-256.
#
# The conversion needs Python 3.9 to 3.12 with torch and coremltools. The
# first run makes a virtual environment in models/.venv-stable (about 1 GB,
# packages from tools/depth-quality/requirements-stable.txt). To use an
# existing one instead: PY=/path/to/python tools/fetch-stable-model.sh
# To reuse files you already have (they are still checked):
#   VDA_WEIGHTS=/path/video_depth_anything_vits.pth VDA_SRC=/path/Video-Depth-Anything
# Converting takes a minute or two.
set -euo pipefail

SRC_REV=4f5ae23172ba60fd7bc11ef671cca678842c7072
SRC_URL="https://github.com/DepthAnything/Video-Depth-Anything/archive/$SRC_REV.tar.gz"
# SHA-256 of `shasum -a 256` over video_depth_anything/ and utils/ *.py, sorted.
SRC_TREE_SHA=7d1f845446578f307b8428bd1cc17a0692b2bb9215a3353608c90c7d1c05d271
HF_REV=256875362cff76724b920335dfb4b29dd611f66e
WEIGHTS_URL="https://huggingface.co/depth-anything/Video-Depth-Anything-Small/resolve/$HF_REV/video_depth_anything_vits.pth"
WEIGHTS_SHA=13379300b739e659f076a59d52e9801bd8d38c541a7e71f73bbca4dcfb013609
WIDTH=518
HEIGHT=392

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PKG=VideoDepthAnythingSmallF16.mlpackage
DEST="$ROOT/models/$PKG"

if [ -f "$DEST/Data/com.apple.CoreML/weights/weight.bin" ]; then
  echo "Already there: $DEST"
  exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# Weights.
WEIGHTS="$TMP/video_depth_anything_vits.pth"
if [ -n "${VDA_WEIGHTS:-}" ]; then
  cp "$VDA_WEIGHTS" "$WEIGHTS"
else
  curl -fL --retry 3 -o "$WEIGHTS" "$WEIGHTS_URL"
fi
echo "$WEIGHTS_SHA  $WEIGHTS" | shasum -a 256 -c -

# Source.
if [ -n "${VDA_SRC:-}" ]; then
  SRC="$(cd "$VDA_SRC" && pwd)"
else
  mkdir "$TMP/src"
  curl -fL --retry 3 -o "$TMP/src.tar.gz" "$SRC_URL"
  tar -xzf "$TMP/src.tar.gz" -C "$TMP/src"
  SRC="$TMP/src/Video-Depth-Anything-$SRC_REV"
fi
tree_sha="$(cd "$SRC" && find video_depth_anything utils -name '*.py' | LC_ALL=C sort | xargs shasum -a 256 | shasum -a 256 | cut -d' ' -f1)"
if [ "$tree_sha" != "$SRC_TREE_SHA" ]; then
  echo "The Video Depth Anything source in $SRC is not the pinned version ($SRC_REV)." >&2
  exit 1
fi

# Python.
if [ -z "${PY:-}" ]; then
  VENV="$ROOT/models/.venv-stable"
  if [ ! -x "$VENV/bin/python" ]; then
    mkdir -p "$ROOT/models"
    python3 -m venv "$VENV"
    "$VENV/bin/python" -m pip install --quiet --upgrade pip
    "$VENV/bin/python" -m pip install --quiet -r "$ROOT/tools/depth-quality/requirements-stable.txt"
  fi
  PY="$VENV/bin/python"
fi

# Convert. Run from the temporary folder, so nothing in the current folder
# is imported by accident.
(cd "$TMP" && "$PY" -W ignore "$ROOT/tools/depth-quality/convert_vda.py" "$SRC" "$WEIGHTS" "$WIDTH" "$HEIGHT" \
  "$TMP/$PKG")

mkdir -p "$ROOT/models"
rm -rf "$DEST"
mv "$TMP/$PKG" "$DEST"
echo "Saved $DEST. Rebuild the plugin to bundle it."
