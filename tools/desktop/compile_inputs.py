"""Fingerprint the shipped inputs used before the guest object link."""

import hashlib
import json
import os
from pathlib import Path
import stat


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

# Exact kit digests after host MPEG/CD stub refreshes in v1.2.30 and v1.2.31.
# Neither generated units nor their headers include these stubs, and only
# v1.2.30 adds a host declaration to MPEG.h. Hash every file so unrelated
# changes (including in a stub or the toolchain) still get a new key.
# This mapping is for guest objects only. The runtime still needs a new link.
MPEG_OBJECT_COMPATIBILITY = {
    # Windows
    "1b6ae96bdc3fe4da6a526f314b1a086f649e5eb99d9b0e8a033ee0768362aea4":
        "fff4dfc42e89511dffeb5af7ebfe2b9a7edaed22bd67b986ed33b15fed7be604",
    "54864ef6dd576c6e610824fa5c4d3ffb19819d2d1b66695b94ecb30386abc219":
        "fff4dfc42e89511dffeb5af7ebfe2b9a7edaed22bd67b986ed33b15fed7be604",
    # Linux
    "e4708030974d50170e265f1e205b5258962395e7cbd920cddfb42cdb7d30cefb":
        "90fa69302b16a724531acd12a603374b58cccc4d6d7a61a7c54ea6f21ff77a81",
    "8b91785dc1aa7662fcee23f42b8d0605970346feaa8d6c9418182514097d514e":
        "90fa69302b16a724531acd12a603374b58cccc4d6d7a61a7c54ea6f21ff77a81",
}


# The v1.2.32 renderer declarations are used only by the host. Match the
# exact header change in the official kits so existing guest objects can relink.
RENDERER_OBJECT_COMPATIBILITY = {
    # Windows
    "0462c536ba5c20a4197fd52cdf22b9e821b3e38a90d4047292b5837365e519d3":
        "fff4dfc42e89511dffeb5af7ebfe2b9a7edaed22bd67b986ed33b15fed7be604",
    # Linux
    "e3fcc3d1a2c50619fa7563658ad6825f4c74fc6a4a3f4f7629fa8af8b758c889":
        "90fa69302b16a724531acd12a603374b58cccc4d6d7a61a7c54ea6f21ff77a81",
}

# The v1.2.33 checksum overload is called only by the native host runtime.
STATE_CHECKSUM_OBJECT_COMPATIBILITY = {
    # linux-x86_64
    "de02c4027d520c1ff1608e2cc509278ec313e4edf725ef355b2ca6bd41762750": "90fa69302b16a724531acd12a603374b58cccc4d6d7a61a7c54ea6f21ff77a81",
    # windows-x86_64
    "badae772ce1065256ee383133e66ce44720beeca40f4f05cabf2270ae113a159": "fff4dfc42e89511dffeb5af7ebfe2b9a7edaed22bd67b986ed33b15fed7be604",
}

# The memory-card restore fix changes a host .cpp under the guest include
# directory. The guest units call its exported stubs and never include this
# implementation. Preserve keys for these exact bytes, in both kit line endings.
MEMORY_CARD_SOURCE = "PS2Recomp/ps2xRuntime/src/lib/Kernel/Stubs/MemoryCard2.cpp"
MEMORY_CARD_OBJECT_COMPATIBILITY = {
    "2ceda1769b3c010c0c816ee02728dec7c1d3abaf3ccd8cd3d0be2e23462de049":
        "68bf0082a4e67a1c57b55d67cf4f0f63b3e8ac2eb04f2679e1566edc9500864e",
    "24be3e780645fcfda191d07640e8ecdad1496e6f72b9bb01fe56709804afac51":
        "38a260a947383da9550ae014a411b322eaa250befca5084518d49ed456e4aab6",
}


def file_sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(256 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def guest_generator_metadata(executable):
    return {"header_layout": GUEST_HEADER_LAYOUT, "sha256": file_sha256(executable)}


def input_tree(root):
    """Enumerate a kit tree without silently skipping redirected or unreadable directories."""
    try:
        info = root.lstat()
    except FileNotFoundError:
        return  # Some search roots are meaningful only on one platform.

    def check_directory(path, info):
        if (not stat.S_ISDIR(info.st_mode)
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"Unsupported guest compiler directory: {path}")

    check_directory(root, info)
    pending = [root]
    while pending:
        with os.scandir(pending.pop()) as entries:
            for entry in entries:
                path = Path(entry.path)
                if entry.is_dir():
                    check_directory(path, entry.stat(follow_symlinks=False))
                    pending.append(path)
                else:
                    yield path


def guest_compile_inputs(bundle):
    digest = raw_guest_compile_inputs(bundle, compatible_card_source=True)
    return (MPEG_OBJECT_COMPATIBILITY | RENDERER_OBJECT_COMPATIBILITY |
            STATE_CHECKSUM_OBJECT_COMPATIBILITY).get(digest, digest)


def raw_guest_compile_inputs(bundle, *, compatible_card_source=False):
    source_paths = {path for root in INCLUDE_ROOTS for path in input_tree(bundle / "source" / root)}
    toolchain = bundle / "toolchain"
    header_paths = {path for root in TOOLCHAIN_HEADERS for path in input_tree(toolchain / root)}
    gcc_paths = {path for path in input_tree(toolchain / "lib/gcc")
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
            relative = path.relative_to(bundle).as_posix()
            content = file_sha256(path)
            if compatible_card_source and relative == "source/" + MEMORY_CARD_SOURCE:
                content = MEMORY_CARD_OBJECT_COMPATIBILITY.get(content, content)
            record = (relative, content)
        elif path.is_dir():
            continue
        else:
            raise ValueError(f"Unsupported guest compiler input: {path}")
        digest.update(json.dumps(record, ensure_ascii=True).encode("ascii") + b"\n")
    return digest.hexdigest()
