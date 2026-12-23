#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
kit="${1:-artifacts/compiler}"
mkdir -p artifacts/state-menu-check
g++ -std=c++20 -O1 -ffunction-sections -fdata-sections \
  -IPS2Recomp/ps2xRuntime/include -I"$kit/source/raylib" \
  tests/native/host_menu_states.cpp -Wl,--gc-sections -pthread \
  -o artifacts/state-menu-check/check
timeout --kill-after=3s 15s artifacts/state-menu-check/check
g++ -std=c++20 -O1 -msse4.1 -ffunction-sections -fdata-sections \
  -DPS2_RUNTIME_LOGS=1 -DPS2X_ENABLE_IOP_RPC_TRACE=0 \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xIOP/include -I"$kit/source/raylib" \
  tests/native/widescreen.cpp PS2Recomp/ps2xRuntime/src/lib/desktop_video.cpp \
  -Wl,--gc-sections -o artifacts/state-menu-check/widescreen
timeout --kill-after=3s 15s artifacts/state-menu-check/widescreen
# Compile the Windows code path against the fixture's raylib window calls.
g++ -std=c++20 -O1 -msse4.1 -ffunction-sections -fdata-sections \
  -D_WIN32 -DPS2_RUNTIME_LOGS=1 -DPS2X_ENABLE_IOP_RPC_TRACE=0 \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xIOP/include -I"$kit/source/raylib" \
  tests/native/desktop_fullscreen.cpp PS2Recomp/ps2xRuntime/src/lib/desktop_video.cpp \
  -Wl,--gc-sections -o artifacts/state-menu-check/desktop-fullscreen
timeout --kill-after=3s 15s artifacts/state-menu-check/desktop-fullscreen
g++ -std=c++20 -O1 -msse4.1 -ffunction-sections -fdata-sections \
  -DPS2_RUNTIME_LOGS=1 -DPS2X_ENABLE_IOP_RPC_TRACE=0 \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xIOP/include \
  -IPS2Recomp/ps2xRuntime/src/lib -I"$kit/source/raylib" \
  tests/native/linux_desktop_fullscreen.cpp PS2Recomp/ps2xRuntime/src/lib/desktop_video.cpp \
  -Wl,--gc-sections -o artifacts/state-menu-check/linux-desktop-fullscreen
timeout --kill-after=3s 15s artifacts/state-menu-check/linux-desktop-fullscreen
g++ -std=c++20 -O1 -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xRuntime/src/lib/native \
  tests/native/frame_output.cpp -pthread -o artifacts/state-menu-check/frame-output
timeout --kill-after=3s 15s artifacts/state-menu-check/frame-output
g++ -std=c++20 -O1 -DPS2X_DESKTOP_VIDEO -ffunction-sections -fdata-sections \
  -IPS2Recomp/ps2xRuntime/include -IPS2Recomp/ps2xRuntime/src/lib -IPS2Recomp/ps2xRuntime/src/lib/native -I"$kit/source/raylib" \
  tests/native/async_builds.cpp PS2Recomp/ps2xRuntime/src/lib/native/native_renderer.cpp \
  -Wl,--gc-sections -pthread -o artifacts/state-menu-check/async-builds
timeout --kill-after=3s 15s artifacts/state-menu-check/async-builds
g++ -std=c++20 -O1 -IPS2Recomp/ps2xRuntime/src/lib \
  tests/native/host_file_reader.cpp -pthread -o artifacts/state-menu-check/host-file-reader
timeout --kill-after=3s 15s artifacts/state-menu-check/host-file-reader
