"""Build the host executable entry point and overrides for the Linux kit."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile


def build_base(root, build, output):
    runtime = root / "PS2Recomp/ps2xRuntime"
    overrides = root / "game/overrides"
    iop_headers = root / "PS2Recomp/ps2xIOP/include"
    raylib = build / "_deps/raylib-src/src"
    sources = [runtime / "src/main.cpp", *sorted(overrides.glob("*.cpp"))]
    flags = ["g++", "-std=c++20", "-O2", "-DNDEBUG", "-msse4.1", "-fno-strict-aliasing",
             "-DPS2_RUNTIME_LOGS=1", "-DPS2X_ENABLE_IOP_RPC_TRACE=0", "-DPS2X_VU1_TRUST_FPU=1",
             "-I" + str(runtime / "include"), "-I" + str(iop_headers), "-I" + str(raylib)]
    digest = hashlib.sha256(repr(flags).encode() + subprocess.check_output(["g++", "--version"]))
    inputs = [sources[0], runtime / "src/lib/native/native_backend.h", runtime / "src/lib/desktop_widescreen.h",
              *(raylib / name for name in ("raylib.h", "raymath.h", "rlgl.h"))]
    for folder in (overrides, runtime / "include", iop_headers):
        inputs.extend(path for path in sorted(folder.rglob("*")) if path.is_file())
    for path in inputs:
        digest.update(os.fsencode(path) + b"\0" + hashlib.sha256(path.read_bytes()).digest())

    cache = root / "artifacts/base"
    cache.mkdir(parents=True, exist_ok=True)
    key = cache / "key.txt"
    objects = [cache / f"base-{index}.o" for index in range(len(sources))]
    if not (key.is_file() and key.read_text() == digest.hexdigest() and all(path.is_file() for path in objects)):
        key.unlink(missing_ok=True)

        def compile_source(source, obj):
            subprocess.run([*flags, "-c", str(source), "-o", str(obj)], check=True)

        try:
            workers = max(1, min(2, int(os.environ.get("SOTC_BUILD_JOBS", "2"))))
        except ValueError:
            workers = 1
        with ThreadPoolExecutor(max_workers=workers) as pool:
            list(pool.map(compile_source, sources, objects))
        key.write_text(digest.hexdigest())

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".base-archive-", dir=output.parent) as folder:
        archive = Path(folder) / output.name
        subprocess.run(["ar", "rcs", str(archive), *map(str, objects)], check=True)
        archive.replace(output)
