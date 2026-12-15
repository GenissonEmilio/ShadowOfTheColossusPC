#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${1:-artifacts/compiler}"
out="${SOTC_STATE_TEST_OUT:-artifacts/runtime-states}"
source_tree=PS2Recomp
if [[ "${2:-}" == --produce-legacy-fixture ]]; then
  source_tree="$kit/source/PS2Recomp"
  fixture_args=(--produce-legacy-fixture "$out/files")
else
  fixture_args=("$out/files" "${@:2}")
fi
mkdir -p "$out"
g++ -std=c++20 -O1 -msse4.1 -fno-strict-aliasing \
  -DPS2_RUNTIME_LOGS=1 -DPS2X_ENABLE_IOP_RPC_TRACE=0 \
  -I"$source_tree/ps2xRuntime/include" -I"$source_tree/ps2xRuntime/src/lib" \
  -I"$source_tree/ps2xRuntime/src/lib/Kernel" \
  -I"$source_tree/ps2xIOP/include" -I"$kit/source/raylib" \
  tests/native/runtime_states.cpp "$source_tree/ps2xTest/src/test_function_table.cpp" \
  -Wl,--start-group "$kit/lib/libps2_runtime.a" "$kit/lib/libps2_iop.a" "$kit/lib/libraylib.a" -Wl,--end-group \
  -L"$kit/lib" -Wl,-rpath-link,"$kit/lib" \
  -lavcodec -lavformat -lavutil -lswresample -lswscale -lGL -lX11 -pthread -ldl -lm -o "$out/check"
timeout --kill-after=3s 90s "$out/check" "${fixture_args[@]}"
