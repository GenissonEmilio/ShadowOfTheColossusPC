#!/usr/bin/env bash
# LAN co-op session over loopback: wire format, JPEG pictures, lobby, join,
# controller, sound and refusals. Needs no network beyond loopback.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p artifacts/coop-check
g++ -std=c++20 -O1 -Wall -Wextra -Werror \
  -IPS2Recomp/ps2xRuntime/include -Ibuild/cmake/_deps/raylib-src/src/external \
  tests/native/coop.cpp PS2Recomp/ps2xRuntime/src/lib/coop/coop.cpp PS2Recomp/ps2xRuntime/src/lib/coop/coop_jpeg.cpp \
  -pthread -o artifacts/coop-check/coop
timeout --kill-after=3s 60s artifacts/coop-check/coop
g++ -std=c++20 -O1 -Wall -Wextra -Werror \
  -IPS2Recomp/ps2xRuntime/include -Ibuild/cmake/_deps/raylib-src/src/external \
  tests/native/coop_menu.cpp PS2Recomp/ps2xRuntime/src/lib/coop/coop.cpp PS2Recomp/ps2xRuntime/src/lib/coop/coop_jpeg.cpp \
  -pthread -o artifacts/coop-check/menu
timeout --kill-after=3s 60s artifacts/coop-check/menu
