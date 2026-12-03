#!/bin/bash
# OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
# GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Checks data/effects/*.effect without running OBS.
#
#   tools/effect-check/check.sh /path/to/obs-studio
#
# 1. Builds a small harness from the libobs effect parser and the OpenGL
#    shader translator in the given obs-studio source checkout.
# 2. Parses each effect exactly as OBS does and writes every shader stage.
# 3. Compiles the GLSL (what OBS runs on macOS and Linux) with glslangValidator.
# 4. Compiles an approximation of the Direct3D 11 HLSL (what OBS runs on
#    Windows) with glslangValidator's HLSL front end. This is not fxc, so it
#    catches type and syntax errors but not every Direct3D rule.
#
# Needs: clang, glslangValidator (brew install glslang), SIMDe (brew install simde).
# The obs-studio checkout needs libobs, libobs-opengl and deps/glad.
set -euo pipefail

OBS="${1:?usage: check.sh /path/to/obs-studio}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

SIMDE="$(brew --prefix simde 2>/dev/null || echo /usr/local)/include"
L="$OBS/libobs"

cp "$ROOT/cmake/obsconfig.h.in" "$WORK/obsconfig.h"

clang -std=c17 -w \
  -I"$L" -I"$OBS/libobs-opengl" -I"$OBS/deps/glad/include" -I"$WORK" -I"$SIMDE" \
  "$HERE/harness.c" \
  "$L/graphics/effect-parser.c" "$L/graphics/shader-parser.c" "$OBS/libobs-opengl/gl-shaderparser.c" \
  "$L/util/cf-lexer.c" "$L/util/cf-parser.c" "$L/util/lexer.c" "$L/util/dstr.c" "$L/util/bmem.c" \
  "$L/util/base.c" "$L/util/utf8.c" "$L/util/platform.c" \
  -o "$WORK/harness"

status=0
for effect in "$ROOT"/data/effects/*.effect; do
  echo "== $(basename "$effect")"
  out="$WORK/out-$(basename "$effect" .effect)"
  mkdir -p "$out"
  "$WORK/harness" "$effect" "$out" || status=1

  for glsl in "$out"/*.vert "$out"/*.frag; do
    [ -e "$glsl" ] || continue
    stage="${glsl##*.}"
    file="$glsl"
    if [ "$stage" = vert ]; then
      # OBS redeclares gl_PerVertex, which glslang only accepts with this
      # extension. Real drivers accept it as is.
      file="$glsl.check.vert"
      sed 's/^#version 330$/#version 330\
#extension GL_ARB_separate_shader_objects : enable/' "$glsl" > "$file"
    fi
    if glslangValidator "$file" > "$WORK/log" 2>&1; then
      echo "  GLSL $(basename "$glsl"): ok"
    else
      echo "  GLSL $(basename "$glsl"): FAILED"; grep -E "ERROR" "$WORK/log" | sed 's/^/    /'; status=1
    fi
  done

  for raw in "$out"/*.raw; do
    [ -e "$raw" ] || continue
    case "$raw" in *.vert.raw) stage=vert ;; *) stage=frag ;; esac
    perl -0pe 's/texture2d/Texture2D/g; s/sampler_state\s+(\w+)\s*\{[^}]*\};/SamplerState $1;/g; s/:\s*TARGET/: SV_Target/g; s/:\s*POSITION/: SV_Position/g' \
      "$raw" > "$raw.hlsl"
    if glslangValidator -D -V -S "$stage" -e main -o /dev/null "$raw.hlsl" > "$WORK/log" 2>&1; then
      echo "  HLSL $(basename "$raw" .raw): ok"
    else
      echo "  HLSL $(basename "$raw" .raw): FAILED"; grep -E "ERROR" "$WORK/log" | sed 's/^/    /'; status=1
    fi
  done
done

exit $status
