#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${1:-artifacts/compiler}"
out="${SOTC_RENDERER_STATE_TEST_OUT:-artifacts/renderer-states}"
mkdir -p "$out"
g++ -std=c++20 -O1 -ffunction-sections -fdata-sections \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xRuntime/src/lib -IPS2Recomp/ps2xIOP/include \
  -I"$kit/source/raylib" -Ibuild/cmake/_deps/raylib-src/src/external/glfw/include \
  tests/native/renderer_states.cpp -Wl,--gc-sections \
  "$kit/lib/libps2_runtime.a" "$kit/lib/libraylib.a" -lGL -lX11 -pthread -ldl -lm -o "$out/check"
# Exercise both the existing history copy and the opt-in FBO rotation with
# identical state, pixel, resize, bloom and presentation-fallback checks.
case_number=0
run_case() {
  case_number=$((case_number + 1))
  local log="$out/history-$history_swap-$case_number.log"
  xvfb-run -a timeout --kill-after=2s 30s "$out/check" "$@" 2>&1 | tee "$log"
  if [[ "$history_swap" == 1 ]]; then
    # A silent fallback would otherwise pass without testing the new path.
    grep -q '\[native:gl\] history swap active at ' "$log"
  fi
}
for history_swap in 0 1; do
  export SOTC_GL_HISTORY_SWAP="$history_swap"
  echo "Temporal graphics: SOTC_GL_HISTORY_SWAP=$history_swap"
  run_case
  run_case legacy-bloom
  run_case shared
  SOTC_NATIVE_SHARED_WAIT=0 run_case shared expect-no-wait
  SOTC_NATIVE_SHARED_WAIT=1 run_case shared legacy-bloom expect-wait
  run_case failed-shared
done
