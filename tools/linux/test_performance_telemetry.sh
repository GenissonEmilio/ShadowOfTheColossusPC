#!/usr/bin/env bash
# Synthetic diagnostic fixtures and benchmark parser; no game data or GPU needed.
set -euo pipefail
cd "$(dirname "$0")/../.."
out="${SOTC_TELEMETRY_TEST_OUT:-artifacts/performance-telemetry}"
mkdir -p "$out"
cxx="${CXX:-g++}"
"$cxx" -std=c++20 -O2 -pthread -IPS2Recomp/ps2xRuntime/include \
  tests/native/thread_load.cpp -o "$out/thread-load"
timeout --kill-after=2s 15s "$out/thread-load"
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -IPS2Recomp/ps2xRuntime/src/lib \
  tests/native/gl_timer_pool.cpp -o "$out/gl-timer-pool"
timeout --kill-after=2s 15s "$out/gl-timer-pool"
python3 -m unittest discover -s tests -p test_desktop_render_benchmark.py -v
python3 -m unittest discover -s tests -p test_performance_trace_summary.py -v
