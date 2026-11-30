#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=artifacts/controller-profile-check
mkdir -p "$out"
g++ -std=c++20 -O1 -Werror=return-type \
  -IPS2Recomp/ps2xRuntime/include \
  -Ibuild/cmake/_deps/raylib-src/src/external/glfw/include \
  tests/native/controller_profile.cpp -o "$out/check"
"$out/check"
