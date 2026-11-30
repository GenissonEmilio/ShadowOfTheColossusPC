#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${1:-artifacts/compiler}"
out="$(mktemp -d)"
trap 'rm -f -- "$out/check" "$out/scalar" "$out/packed"; rmdir -- "$out"' EXIT

"${CXX:-g++}" -std=c++20 -O2 -msse4.1 -fno-strict-aliasing \
  -DPS2_RUNTIME_LOGS=1 -DPS2X_ENABLE_IOP_RPC_TRACE=0 \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xIOP/include -I"$kit/source/raylib" \
  tests/native/vu1_packed_normalize.cpp PS2Recomp/ps2xTest/src/test_function_table.cpp \
  -Wl,--start-group "$kit/lib/libps2_runtime.a" "$kit/lib/libps2_iop.a" "$kit/lib/libraylib.a" \
  -Wl,--end-group -L"$kit/lib" -Wl,-rpath-link,"$kit/lib" \
  -lavcodec -lavformat -lavutil -lswresample -lswscale -lGL -lX11 -pthread -ldl -lm -o "$out/check"

for mode in scalar packed; do
  enabled=0
  if [[ "$mode" == packed ]]; then enabled=1; fi
  env -u PS2X_VU1_EXACT PS2X_VU1_PACKED_NORMALIZE="$enabled" PS2X_PAL_PROFILE=0 \
    timeout --kill-after=3s 30s "$out/check" > "$out/$mode"
done
diff -u "$out/scalar" "$out/packed"
cat "$out/packed"
