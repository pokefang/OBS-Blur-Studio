#!/bin/bash
# Downloads Apple's Core ML conversion of Depth Anything V2 Small (fp16) into
# models/, which git ignores. The Depth Blur filter needs it on macOS.
#
#   tools/fetch-depth-model.sh
#
# Source: https://huggingface.co/apple/coreml-depth-anything-v2-small
# License: Apache-2.0 (only the Small model is; Base and larger are not).
# Pinned to one revision, and the large files are checked by SHA-256.
set -euo pipefail

REV=cfef6f6f2a70783dedc0bfae40cecbc2052285d3
BASE="https://huggingface.co/apple/coreml-depth-anything-v2-small/resolve/$REV"
PKG=DepthAnythingV2SmallF16.mlpackage
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/models/$PKG"

if [ -f "$DEST/Data/com.apple.CoreML/weights/weight.bin" ]; then
  echo "Already there: $DEST"
  exit 0
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fetch() {
  local path="$1" sha="${2:-}"
  mkdir -p "$TMP/$PKG/$(dirname "$path")"
  curl -fL --retry 3 -o "$TMP/$PKG/$path" "$BASE/$PKG/$path"
  if [ -n "$sha" ]; then
    echo "$sha  $TMP/$PKG/$path" | shasum -a 256 -c -
  fi
}

fetch Manifest.json
fetch Data/com.apple.CoreML/model.mlmodel 44ac97a3efcfd52113183fb2862ff59cd0368e9ec2e30a90a54980dd11407042
fetch Data/com.apple.CoreML/weights/weight.bin fa60d9b6a155734f59029ebb882fd54e549bfaee3539c1a9cbd2cbbab64a0fed

mkdir -p "$ROOT/models"
rm -rf "$DEST"
mv "$TMP/$PKG" "$DEST"
echo "Saved $DEST"
