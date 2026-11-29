#!/bin/bash
# Times the depth model on this Mac. Needs tools/fetch-depth-model.sh first.
#
#   tools/depth-bench/run.sh [path/to/Model.mlmodelc]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

MODEL="${1:-}"
if [ -z "$MODEL" ]; then
  xcrun coremlcompiler compile "$ROOT/models/DepthAnythingV2SmallF16.mlpackage" "$WORK" > /dev/null
  MODEL="$WORK/DepthAnythingV2SmallF16.mlmodelc"
fi

clang -O2 -Wall -Wextra -fobjc-arc "$HERE/bench.c" "$ROOT/src/depth-model.m" \
  -framework Foundation -framework CoreML -framework CoreVideo -framework Accelerate \
  -o "$WORK/bench"
"$WORK/bench" "$MODEL"
