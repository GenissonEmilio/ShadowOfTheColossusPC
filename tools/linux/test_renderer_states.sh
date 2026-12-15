#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${1:-artifacts/compiler}"
out="${SOTC_RENDERER_STATE_TEST_OUT:-artifacts/renderer-states}"
mkdir -p "$out"
g++ -std=c++20 -O1 -ffunction-sections -fdata-sections \
  -DSOTC_TEST_HOST_FLUSH \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xRuntime/src/lib -IPS2Recomp/ps2xIOP/include \
  -I"$kit/source/raylib" -Ibuild/cmake/_deps/raylib-src/src/external/glfw/include \
  tests/native/renderer_states.cpp -Wl,--gc-sections,--wrap=glFlush \
  "$kit/lib/libps2_runtime.a" "$kit/lib/libraylib.a" -lGL -lX11 -pthread -ldl -lm -o "$out/check"
xvfb-run -a timeout --kill-after=2s 30s "$out/check"
xvfb-run -a timeout --kill-after=2s 30s "$out/check" legacy-bloom
xvfb-run -a timeout --kill-after=2s 30s "$out/check" shared
SOTC_NATIVE_SHARED_WAIT=0 xvfb-run -a timeout --kill-after=2s 30s "$out/check" shared expect-no-wait
SOTC_NATIVE_SHARED_WAIT=1 SOTC_NATIVE_SHARED_BUFFER=cap30 \
  xvfb-run -a timeout --kill-after=2s 30s "$out/check" shared legacy-bloom expect-wait cap30-buffer
xvfb-run -a timeout --kill-after=2s 30s "$out/check" failed-shared
