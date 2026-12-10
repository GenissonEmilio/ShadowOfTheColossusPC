#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$root"
native='./celosia configure && nice -n 10 cmake --build build/cmake --target ps2_runtime ps2_recomp -j2 && nice -n 10 python3 tools/linux/prepare_compiler.py && python3 tools/linux/collect_licenses.py --kind native'
if [[ "${1:-}" == --refresh-runtime ]]; then
  refresh_base=$(python3 tools/desktop/release/select_compiler.py linux-x86_64 \
    --validate-native-checkout --prior-source artifacts/compiler/source)
  native='./celosia configure && nice -n 10 cmake --build build/cmake --target ps2_runtime -j2 && python3 tools/desktop/release/runtime_refresh.py artifacts/compiler build/cmake linux-x86_64'
  [[ "$refresh_base" != --refresh-base ]] || native+=' --refresh-base'
fi
docker build --cpuset-cpus=0,1 -t sotc-linux-builder -f tools/linux/Dockerfile .
docker run --rm --init --cpus=2 -u "$(id -u):$(id -g)" -e HOME=/tmp \
  -e CELOSIA_CMAKE_ARGS='-DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_IOP_RPC_TRACE=OFF -DCMAKE_CXX_FLAGS=-msse4.1 -DPS2X_ENABLE_VULKAN=ON -DPS2X_VULKAN_INCLUDE_DIR=/opt/sotc-vulkan-headers/usr/include' \
  -v "$root:/src:z" sotc-linux-builder bash -c "$native"
# The GTK packager is intentionally separate from the C++ compilation kit.
docker build --cpuset-cpus=0,1 -t sotc-desktop-builder -f tools/desktop/release/Dockerfile .
docker run --rm --init --cpus=2 -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$root:/src:z" \
  sotc-desktop-builder python3 -m PyInstaller --noconfirm --clean \
  --distpath artifacts/frozen --workpath artifacts/pyinstaller tools/desktop/release/launcher.spec
docker run --rm --init --cpus=2 -u "$(id -u):$(id -g)" -v "$root:/src:z" \
  sotc-desktop-builder python3 tools/linux/collect_licenses.py --kind launcher
mkdir -p artifacts/compiler-check
ln -sfn ../compiler artifacts/compiler-check/compiler
docker run --rm --init --cpus=2 --network=none -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$root:/src:z" \
  sotc-linux-builder python3 tools/linux/test_compiler.py --program /src/artifacts/compiler-check
python3 tools/desktop/release/package_linux.py
