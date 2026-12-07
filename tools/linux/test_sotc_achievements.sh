#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out="$(mktemp -d)"
trap 'rm -f -- "$out/check"; rmdir -- "$out"' EXIT

"${CXX:-g++}" -std=c++20 -O1 -msse4.1 -fno-strict-aliasing -Wall -Wextra -Werror \
  -isystem PS2Recomp/ps2xRuntime/include -isystem PS2Recomp/ps2xIOP/include \
  tests/native/sotc_achievements.cpp -o "$out/check"
timeout --kill-after=3s 10s "$out/check"
