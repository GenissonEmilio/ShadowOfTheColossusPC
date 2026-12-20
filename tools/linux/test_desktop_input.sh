#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p artifacts/keyboard-mouse-check
g++ -std=c++20 -O1 -msse4.1 -ffunction-sections -fdata-sections \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xIOP/include -Iartifacts/compiler/source/raylib \
  -Ibuild/cmake/_deps/raylib-src/src/external/glfw/include -Ibuild/cmake/_deps/raylib-src/src/external \
  tests/native/desktop_input.cpp PS2Recomp/ps2xRuntime/src/lib/coop/coop.cpp \
  PS2Recomp/ps2xRuntime/src/lib/coop/coop_jpeg.cpp -Wl,--gc-sections -pthread \
  -o artifacts/keyboard-mouse-check/packets
timeout --kill-after=3s 10s artifacts/keyboard-mouse-check/packets artifacts/keyboard-mouse-check/profile.cfg
timeout --kill-after=3s 10s artifacts/keyboard-mouse-check/packets artifacts/keyboard-mouse-check/profile.cfg --stick-deadzones
