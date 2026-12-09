"""Relink the v1.2.29 guest objects against a newly built desktop runtime."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/desktop"))
from compile_inputs import file_sha256, guest_compile_inputs, guest_generator_metadata, raw_guest_compile_inputs

BASE_TAG = "v1.2.29"
BASE_COMMIT = "857cbbb9621e0c0637c813bfa90a26f3a4b7e691"
BASE_SHA256 = {
    "linux-x86_64": "e088a99f9288c236e3a5b178260bb183fa4395241d099e9d535a728bb5d91742",
    "windows-x86_64": "8e29c2a8d4b7a8ad1a609d8c4460a78a0e807f8708d39237814e6d770786d78b",
}
BASE_IDS = {"linux-x86_64": "95865799f5010949bb274b2d", "windows-x86_64": "0b6ec1fc47be80f8309d79c3"}
RUNTIME = "lib/libps2_runtime.a"
SOURCES = {"PS2Recomp/ps2xRuntime/src/lib/" + name for name in (
    "Kernel/Stubs/CD.cpp", "Kernel/Stubs/MPEG.cpp", "Kernel/Stubs/MPEG.h",
    "desktop_video.cpp", "native/native_renderer_gl.cpp", "native/vulkan/vk_backend.cpp",
    "native/vulkan/shaders/geometry.vert", "native/vulkan/shaders/geometry.frag",
    "native/vulkan/shaders/native_geometry_spv.h",
)}
SUPPORT = {"tools/desktop/compile_inputs.py", "tools/desktop/release/runtime_refresh.py",
           "tools/desktop/release/select_compiler.py", "tools/windows/package.py",
           "tools/linux/build.sh", "tools/linux/test_mpeg_cd_drain.sh", "tests/native/mpeg_cd_drain.cpp"}


def production_runtime(compiler, build, system, prefix):
    cache = {}
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        key, sep, value = line.partition("=")
        if sep and not key.startswith(("#", "//")):
            cache[key.split(":")[0]] = value
    required = {"CMAKE_BUILD_TYPE": "Release", "PS2X_ENABLE_VULKAN": "ON",
                "PS2X_ENABLE_FFMPEG": "ON", "PS2X_ENABLE_IOP_RPC_TRACE": "OFF",
                "PS2X_ENABLE_DEBUG_UI": "OFF", "PS2X_ENABLE_AGRESSIVE_LOGS": "OFF"}
    if (any(cache.get(key) != value for key, value in required.items())
            or "-msse4.1" not in cache["CMAKE_CXX_FLAGS"].split()
            or Path(cache["PS2Runtime_SOURCE_DIR"]).resolve() != ROOT / "PS2Recomp/ps2xRuntime"):
        raise ValueError("Expected the production desktop runtime configuration")
    target = Path(cache["PS2Runtime_BINARY_DIR"]).resolve()
    if not target.is_relative_to(build.resolve()) or target.name != "ps2xRuntime":
        raise ValueError("Unexpected ps2_runtime build directory")
    for name in ("raylib.h", "raymath.h", "rlgl.h"):
        built = Path(cache["raylib_SOURCE_DIR"]) / name
        prior = compiler / "source/raylib" / name
        if built.read_bytes().replace(b"\r\n", b"\n") != prior.read_bytes().replace(b"\r\n", b"\n"):
            raise ValueError(f"Runtime raylib header mismatch: {name}")
    windows = system == "windows-x86_64"
    if windows:
        driver = Path(cache["CMAKE_CXX_COMPILER"]).resolve()
        if (prefix is None or driver.parent != (prefix / "bin").resolve()
                or driver.name.lower() not in ("c++.exe", "g++.exe")):
            raise ValueError("Expected the configured UCRT64 compiler")

        def gcc_version(executable):
            banner = subprocess.check_output([str(executable), "--version"]).splitlines()[0]
            return banner.split(maxsplit=1)[1:]

        if gcc_version(driver) != gcc_version(compiler / "toolchain/bin/g++.exe"):
            raise ValueError("Runtime GCC version or MSYS2 revision mismatch")
    for name in ("avcodec", "avformat", "avutil", "swresample", "swscale"):
        major = cache[f"FFMPEG_lib{name}_VERSION"].split(".")[0]
        if windows:
            matches = any((compiler / "toolchain/bin" / f"{lib}{name}-{major}.dll").is_file()
                          for lib in ("", "lib"))
        else:
            matches = (compiler / "lib" / f"lib{name}.so.{major}").is_file()
        if not major.isdecimal() or not matches:
            raise ValueError(f"Runtime FFmpeg ABI mismatch: {name}")
    return target / "libps2_runtime.a"


def refresh_runtime(compiler, build, system, *, prefix=None):
    metadata = compiler / "manifest.json"
    manifest = json.loads(metadata.read_bytes())
    generator = compiler / ("bin/ps2_recomp.exe" if system == "windows-x86_64" else "bin/ps2_recomp")
    expected = manifest["guest_compile_inputs"]
    if (manifest["build_id"] != BASE_IDS[system] or manifest["link_inputs"].count(RUNTIME) != 1
            or guest_generator_metadata(generator) != manifest["guest_generator"]
            or raw_guest_compile_inputs(compiler) != expected):
        raise ValueError("Prior guest compiler inputs or generator mismatch")
    library = production_runtime(compiler, build, system, prefix)
    digest = file_sha256(library)
    if digest == file_sha256(compiler / RUNTIME):
        raise ValueError("Runtime archive was not updated")
    for relative in SOURCES | SUPPORT:
        dest = compiler / "source" / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        # Match each official archive even with a differently configured checkout.
        if "/Kernel/Stubs/" in relative:
            data = (ROOT / relative).read_bytes().replace(b"\r\n", b"\n")
            dest.write_bytes(data.replace(b"\n", b"\r\n") if system == "windows-x86_64" else data)
        else:
            shutil.copy2(ROOT / relative, dest)
    if guest_compile_inputs(compiler) != expected:
        raise ValueError("Runtime refresh changed guest compiler inputs")
    shutil.copy2(library, compiler / RUNTIME)
    identity = hashlib.sha256(b"sotc-desktop-runtime-v1\0" + bytes.fromhex(manifest["build_id"])
                              + bytes.fromhex(digest))
    manifest["build_id"] = identity.hexdigest()[:24]
    manifest.pop("compatible_build_ids", None)
    metadata.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Refreshed {system} runtime {manifest['build_id']}, guest input fingerprint {expected}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("system", choices=BASE_SHA256)
    parser.add_argument("--prefix", type=Path)
    args = parser.parse_args()
    refresh_runtime(args.compiler, args.build, args.system, prefix=args.prefix)
