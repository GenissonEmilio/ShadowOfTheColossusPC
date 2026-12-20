#!/usr/bin/env bash
# The title menu's Multiplayer lettering (recipes, composition, halo, palette,
# atlas rows, swizzled 4-bit textures) on a synthetic font: no game needed.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p artifacts/title-lettering-check
g++ -std=c++20 -O1 -Wall -Wextra -Werror -IPS2Recomp/ps2xRuntime/include \
  tests/native/title_lettering.cpp -o artifacts/title-lettering-check/lettering
timeout --kill-after=3s 60s artifacts/title-lettering-check/lettering
