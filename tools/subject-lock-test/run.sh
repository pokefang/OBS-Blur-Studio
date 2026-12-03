#!/bin/bash
# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds and runs the subject lock unit test (no libobs, no model).
#   tools/subject-lock-test/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
clang -std=c17 -O2 -Wall -Wextra -I"$ROOT/src" "$HERE/lock-test.c" "$ROOT/src/subject-lock.c" -lm -o "$WORK/lock-test"
"$WORK/lock-test"
