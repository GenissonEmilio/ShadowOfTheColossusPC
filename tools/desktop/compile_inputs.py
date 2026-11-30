"""Fingerprint the shipped inputs used before the guest object link."""

import hashlib
import json


INCLUDE_ROOTS = (
    "PS2Recomp/ps2xRuntime/include",
    "PS2Recomp/ps2xIOP/include",
    "raylib",
    "PS2Recomp/ps2xRuntime/src/lib/Kernel",
)
TOOLCHAIN_HEADERS = (
    "include",
    "x86_64-w64-mingw32/include",
    "lib/clang",
    "sysroot/usr/include",
    "sysroot/usr/local/include",
)
COMPILE_DRIVERS = {"g++", "clang++", "as", "g++.exe", "clang++.exe", "as.exe"}
GUEST_HEADER_LAYOUT = "quoted-local-v1"


def file_sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(256 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def guest_generator_metadata(executable):
    return {"header_layout": GUEST_HEADER_LAYOUT, "sha256": file_sha256(executable)}


def guest_compile_inputs(bundle):
    source_paths = {path for root in INCLUDE_ROOTS for path in (bundle / "source" / root).rglob("*")}
    toolchain = bundle / "toolchain"
    header_paths = {path for root in TOOLCHAIN_HEADERS for path in (toolchain / root).rglob("*")}
    gcc_paths = {path for path in (toolchain / "lib/gcc").rglob("*")
                 if path.suffix.lower() not in {".a", ".o", ".lib"}
                 and path.name not in {"collect2", "collect2.exe"}
                 and not path.name.startswith("liblto_plugin.so")}
    drivers = {path for path in (toolchain / "bin").glob("*")
               if path.name in COMPILE_DRIVERS or path.suffix.lower() == ".dll"}
    shared = {path for path in (toolchain / "lib").glob("*") if ".so" in path.name}
    paths = source_paths | header_paths | gcc_paths | drivers | shared

    digest = hashlib.sha256(b"sotc-guest-compile-inputs-v1-local-headers\0")
    for path in sorted(paths, key=lambda p: p.relative_to(bundle).as_posix()):
        if path.is_file():
            record = (path.relative_to(bundle).as_posix(), file_sha256(path))
        elif path.is_dir():
            continue
        else:
            raise ValueError(f"Unsupported guest compiler input: {path}")
        digest.update(json.dumps(record, ensure_ascii=True).encode("ascii") + b"\n")
    return digest.hexdigest()
