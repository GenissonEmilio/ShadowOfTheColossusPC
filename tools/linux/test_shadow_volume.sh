#!/usr/bin/env bash
set -euo pipefail
out=${SOTC_SHADOW_VOLUME_OUT:-artifacts/shadow-volume}
mkdir -p "$out"
g++ -std=c++20 -O1 -Wall -Wextra -Werror tests/native/shadow_volume.cpp -o "$out/check"
"$out/check"
