"""Create the relocatable Windows compiler kit and native launcher ZIP."""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
PRODUCT = "ShadowOfTheColossusPC"
PLATFORM = "windows-x86_64"
UCRT_PACKAGE = "mingw-w64-ucrt-x86_64-"
COMPILER_PACKAGES = ("gcc", "crt", "headers", "binutils", "winpthreads", "windows-default-manifest")
LLD_EXECUTABLE = "toolchain/bin/ld.lld.exe"
PRESENTATION_RUNTIME = "PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp"
RUNTIME_REFRESH = {
    "PS2Recomp/ps2xRuntime/src/lib/desktop_video.cpp": "lib/libps2_runtime.a",
    PRESENTATION_RUNTIME: "lib/libps2_runtime.a",
    "PS2Recomp/ps2xRuntime/src/lib/native/native_renderer_gl.cpp": "lib/libps2_runtime.a",
    "game/overrides/sotc_native.cpp": "lib/libsotc-windows-base.a",
}
sys.path[:0] = [str(ROOT / "tools" / part) for part in ("desktop", "desktop/release", "linux")]
from compiler_manifest import enable_utf8
from compiler_recipe import refresh_recipe
import runtime_refresh as native
from compile_inputs import guest_compile_inputs, guest_generator_metadata
from model import VERSION
from select_compiler import validate_native_checkout
from stage_source import stage_source


def copy(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)


def run(*args):
    return subprocess.check_output([str(arg) for arg in args], text=True, encoding="utf-8")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def exactly_one(directory, name):
    matches = list(directory.rglob(name))
    if len(matches) != 1:
        raise ValueError(f"Expected one {name} in {directory}, found {matches}")
    return matches[0]


def compiler_files(prefix):
    files = run("pacman", "-Qql", *(UCRT_PACKAGE + package for package in COMPILER_PACKAGES))
    tools = {"g++.exe", "as.exe", "ld.exe", "windres.exe"}
    for filename in files.splitlines():
        if not filename.startswith("/ucrt64/") or filename.endswith("/"):
            continue
        relative = Path(filename.removeprefix("/ucrt64/"))
        if (relative.parts[0] == "include"
            or relative.parts[:2] in (("lib", "gcc"), ("x86_64-w64-mingw32", "include"),
                                      ("x86_64-w64-mingw32", "lib"))
            or (relative.parts[0] == "lib" and relative.suffix in (".o", ".a"))
            or (relative.parent == Path("bin") and relative.name in tools)):
            source = prefix / relative
            if source.is_file():
                yield source


def dependency_closure(root, prefix):
    """Inspect native PE imports. Dependencies outside UCRT64 are system DLLs."""
    bin_dir = prefix / "bin"
    dlls = {path.name.casefold(): path for path in bin_dir.glob("*.dll")}
    pending = [path for path in root.rglob("*") if path.suffix.lower() in (".exe", ".dll", ".pyd")]
    processed = set()
    objdump = bin_dir / "objdump.exe"
    while pending:
        binary = pending.pop()
        identity = binary.resolve()
        if identity in processed:
            continue
        processed.add(identity)
        imports = re.findall(r"DLL Name: (\S+)", run(objdump, "-p", binary))
        for name in imports:
            source = dlls.get(name.casefold())
            if not source:
                if name.casefold().startswith(("msys-", "cygwin")):
                    raise ValueError(f"{binary} imports unexpected POSIX DLL {name}")
                continue
            destination = root / "compiler/toolchain/bin" / source.name
            if not destination.exists():
                copy(source, destination)
                pending.append(destination)


def stage_launcher(root, build):
    copy(exactly_one(build, f"{PRODUCT}.exe"), root / f"{PRODUCT}.exe")
    shutil.copytree(ROOT / "tools/desktop", root / "desktop",
                    ignore=shutil.ignore_patterns("release", "__pycache__", "*.pyc"))
    shutil.copytree(ROOT / "game/achievements", root / "desktop/assets/achievements")
    copy(ROOT / "tools/windows/windows_bootstrap.py", root / "desktop/windows_bootstrap.py")
    copy(ROOT / "tools/windows/LEIA-ME.txt", root / "LEIA-ME.txt")
    copy(ROOT / "LICENSE", root / "LICENSE")
    copy(ROOT / "recomplauncher.json", root / "recomplauncher.json")
    controller_db = ROOT / "PS2Recomp/ps2xRuntime/third_party/gamecontrollerdb"
    copy(controller_db / "gamecontrollerdb.txt", root / "desktop/assets/gamecontrollerdb.txt")


def reuse_compiler(root, archive, expected_hash, expected_build_id, *, recipe_refresh=False):
    if sha256(archive) != expected_hash:
        raise ValueError(f"Previous Windows package SHA-256 mismatch: {archive}")
    with zipfile.ZipFile(archive) as source:
        release = json.loads(source.read(f"{PRODUCT}/release.json"))
        manifest = json.loads(source.read(f"{PRODUCT}/compiler/manifest.json"))
        if release["platform"] != PLATFORM or manifest["build_id"] != expected_build_id:
            raise ValueError("Previous Windows package platform or compiler build_id mismatch")
        files = [info for info in source.infolist() if info.filename.startswith(f"{PRODUCT}/compiler/")]
        source.extractall(root.parent, files)
    if recipe_refresh:
        refresh_recipe(root / "compiler", PLATFORM, f"v{release['version']}", expected_hash)
    print(f"Reused compiler build_id {expected_build_id} from {archive.name}", flush=True)


def object_path(entry):
    if "output" in entry:
        return entry["output"].replace("\\", "/")
    arguments = command_arguments(entry)
    return arguments[arguments.index("-o") + 1].replace("\\", "/") if "-o" in arguments else ""


def command_arguments(entry):
    if "arguments" in entry:
        return entry["arguments"]
    split = ctypes.windll.shell32.CommandLineToArgvW
    split.argtypes = (ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int))
    split.restype = ctypes.POINTER(ctypes.c_wchar_p)
    count = ctypes.c_int()
    values = split(entry["command"], ctypes.byref(count))
    if not values:
        raise ValueError("Invalid Windows CMake compilation command")
    try:
        return values[:count.value]
    finally:
        free = ctypes.windll.kernel32.LocalFree
        free.argtypes = (ctypes.c_void_p,)
        free.restype = ctypes.c_void_p
        free(values)


def refresh_runtime(root, build, prefix):
    """Relink the corrected host units without changing the verified guest kit."""
    compiler = root / "compiler"
    toolchain = compiler / "toolchain"
    metadata = compiler / "manifest.json"
    manifest = json.loads(metadata.read_bytes())
    expected = manifest["guest_compile_inputs"]
    if guest_compile_inputs(compiler) != expected:
        raise ValueError("Previous compiler kit does not match its guest input fingerprint")

    raylib = build / "_deps/raylib-src"
    upstream = json.loads((compiler / "upstream/sources.json").read_bytes())
    if run("git", "-C", raylib, "rev-parse", "HEAD").strip() != upstream["raylib"]["commit"]:
        raise ValueError("Runtime refresh requires the prior raylib and its private headers")
    source_root = compiler / "source"
    for relative in (*RUNTIME_REFRESH, "PS2Recomp/ps2xRuntime/src/lib/desktop_frame_pacing.h",
                     "game/overrides/sotc_shadow_volume.h",
                     "tools/windows/package.py", "tools/desktop/release/select_compiler.py"):
        copy(ROOT / relative, source_root / relative)

    commands = json.loads((build / "compile_commands.json").read_bytes())
    match = re.search(r"^PS2X_VULKAN_INCLUDE_DIR:PATH=(.+)$",
                      (build / "CMakeCache.txt").read_text(encoding="utf-8"), re.MULTILINE)
    vulkan_headers = Path(match[1]).resolve() if match else None
    if vulkan_headers is None or not (vulkan_headers / "vulkan/vulkan.h").is_file():
        raise ValueError("Runtime refresh requires the configured desktop Vulkan headers")
    system = Path(os.environ["SystemRoot"])
    environment = dict(os.environ, PATH=os.pathsep.join(map(str, (toolchain / "bin", system / "System32", system))))
    # Reuse the configure step's per-target flags. Resolve toolchain include
    # paths and driver helpers against the archived kit instead of current MSYS2.
    sdk_path = re.compile("|".join(re.escape(name) for name in (str(prefix), prefix.as_posix())), re.IGNORECASE)
    checkout_paths = "|".join(re.escape(name) for name in (str(ROOT), ROOT.as_posix()))
    checkout_path = re.compile(rf"(?:{checkout_paths})(?=[\\/](?:PS2Recomp|game|tools)[\\/])", re.IGNORECASE)
    args = [str(toolchain / "bin/g++.exe"), "--sysroot=" + toolchain.as_posix(),
            "-B" + (toolchain / "bin").as_posix() + "/", "-B" + (toolchain / "lib").as_posix() + "/",
            "-idirafter", str(toolchain / "include")]
    archiver = prefix / "bin/ar.exe"
    identity = hashlib.sha256(b"sotc-windows-runtime-refresh-v1\0" + manifest["build_id"].encode("ascii"))
    with tempfile.TemporaryDirectory(prefix="sotc-runtime-") as temporary:
        # Keep host-only Vulkan headers out of the archived guest include tree.
        host_headers = Path(temporary) / "headers"
        for name in ("vulkan", "vk_video"):
            if (vulkan_headers / name).is_dir():
                shutil.copytree(vulkan_headers / name, host_headers / name)
        for source, archive in RUNTIME_REFRESH.items():
            # Windows-only test executables compile some of these sources too.
            # Keep the command whose object belongs to the archive's target.
            target = f"CMakeFiles/{Path(archive).stem.removeprefix('lib')}.dir/"
            matches = [item for item in commands if Path(item["file"]).resolve() == ROOT / source
                       and target in object_path(item)]
            if len(matches) != 1 or archive not in manifest["link_inputs"]:
                raise ValueError(f"Missing compatible build command or archive for {source}")
            entry = matches[0]
            flags = [checkout_path.sub(lambda _match: source_root.as_posix(),
                                       sdk_path.sub(lambda _match: toolchain.as_posix(), value))
                     for value in command_arguments(entry)[1:]]
            flags[flags.index("-c") + 1] = str(source_root / source)
            output = flags.index("-o") + 1
            obj = Path(temporary) / Path(flags[output]).name
            flags[output] = str(obj)
            library = compiler / archive
            members = run(archiver, "t", library).splitlines()
            if members.count(obj.name) != 1:
                raise ValueError(f"Cannot replace a unique {obj.name} in {archive}")
            host_include = ["-isystem", str(host_headers)] if source == PRESENTATION_RUNTIME else []
            subprocess.run([*args, *host_include, *flags], cwd=entry["directory"], env=environment, check=True)
            subprocess.run([str(archiver), "r", str(library), str(obj)], check=True)
            if run(archiver, "t", library).splitlines() != members:
                raise ValueError(f"Runtime archive member order changed: {archive}")
            verified = Path(temporary) / "verified"
            verified.mkdir(exist_ok=True)
            subprocess.run([str(archiver), "x", str(library), obj.name], cwd=verified, check=True)
            if sha256(verified / obj.name) != sha256(obj):
                raise ValueError(f"Runtime archive member contents differ: {archive}/{obj.name}")
            identity.update(bytes.fromhex(sha256(library)))
    if guest_compile_inputs(compiler) != expected:
        raise ValueError("Runtime refresh changed guest compiler inputs")
    manifest["build_id"] = identity.hexdigest()[:24]
    manifest.pop("compatible_build_ids", None)
    metadata.write_text(json.dumps(manifest) + "\n", encoding="utf-8")
    print(f"Refreshed Windows runtime {manifest['build_id']}, guest input fingerprint {expected}", flush=True)


def package(build, prefix, destination, previous=None, *, refresh=False, recipe_refresh=False, native_refresh=False):
    destination.mkdir(parents=True, exist_ok=True)
    root = destination / PRODUCT
    root.mkdir()
    stage_launcher(root, build)
    if previous:
        reuse_compiler(root, *previous, recipe_refresh=recipe_refresh)
        if native_refresh:
            if previous[1] != native.BASE_SHA256[PLATFORM]:
                raise ValueError(f"Runtime refresh requires the published {native.BASE_TAG} Windows kit")
            compiler = root / "compiler"
            validate_native_checkout(PLATFORM, compiler / "source")
            native.refresh_runtime(compiler, build, PLATFORM, prefix=prefix)
        elif refresh:
            refresh_runtime(root, build, prefix)
    else:
        stage_compiler(build, prefix, root)
    write_archive(root)


def stage_compiler(build, prefix, root):
    compiler = root / "compiler"
    compiler.mkdir()
    kit = compiler / "toolchain"
    kit.mkdir()
    stage_source(ROOT, build, compiler)
    runner = compiler / "source/PS2Recomp/ps2xRuntime/src/runner"
    extra = [path for path in runner.iterdir() if path.name != "register_functions.cpp"]
    if extra:
        raise ValueError(f"Generated runner files must be outside the source tree: {extra}")

    for executable in ("ps2_recomp", "sotc-video-tool", "sotc-input-tool"):
        copy(exactly_one(build, executable + ".exe"), compiler / "bin" / (executable + ".exe"))
    link_inputs = []
    for library in ("libsotc-windows-base.a", "libps2_runtime.a", "libps2_iop.a", "libraylib.a"):
        relative = "lib/" + library
        copy(exactly_one(build, library), compiler / relative)
        link_inputs.append(relative)
    for library in ("libavcodec", "libavformat", "libavutil", "libswresample", "libswscale"):
        relative = "lib/" + library + ".dll.a"
        copy(prefix / relative, compiler / relative)
        link_inputs.append(relative)
        dlls = list((prefix / "bin").glob(library.removeprefix("lib") + "-*.dll"))
        if not dlls:
            dlls = list((prefix / "bin").glob(library + "-*.dll"))
        if len(dlls) != 1:
            raise ValueError(f"Expected one {library} DLL, found {dlls}")
        copy(dlls[0], kit / "bin" / dlls[0].name)

    subprocess.run([str(prefix / "bin/windres.exe"), "-I", str(ROOT / "tools/windows"),
                    str(ROOT / "tools/windows/utf8.rc"), str(compiler / "lib/utf8.o")], check=True)
    for source in compiler_files(prefix):
        copy(source, kit / source.relative_to(prefix))
    clang = prefix / "bin/clang.exe"
    resource = Path(run(clang, "-print-resource-dir").strip()).resolve()
    copy(clang, kit / "bin/clang++.exe")
    shutil.copytree(resource / "include", kit / "lib/clang" / resource.name / "include")
    # Ship the linker from UCRT64 without bringing its development headers
    # into the guest compilation search path.
    lld = compiler / LLD_EXECUTABLE
    copy(prefix / "bin" / lld.name, lld)
    for name in ("bin/g++.exe", "bin/as.exe", "bin/ld.exe", "bin/windres.exe",
                 "include/stdint.h", "lib/crt2.o", "lib/libstdc++.a"):
        if not (kit / name).is_file():
            raise FileNotFoundError(f"Toolchain file {name} was not staged")
    # Drivers and their assembler and linker helpers must agree on UTF-8 paths.
    tools = [kit / "bin" / name for name in ("g++.exe", "clang++.exe", "as.exe", "ld.exe")]
    tools.append(lld)
    tools.extend(exactly_one(kit / "lib/gcc", name) for name in ("cc1plus.exe", "collect2.exe"))
    for executable in tools:
        try:
            enable_utf8(executable)
        except Exception as error:
            raise RuntimeError(f"Could not configure the UTF-8 manifest in {executable}") from error
    for name in ("SDL2.dll", "python.exe"):
        copy(prefix / "bin" / name, kit / "bin" / name)
    # sdl2-compat can load SDL3 by name at runtime instead of importing it.
    if (prefix / "bin/SDL3.dll").is_file():
        copy(prefix / "bin/SDL3.dll", kit / "bin/SDL3.dll")
    archives = list((prefix / "bin").glob("libarchive-*.dll"))
    if len(archives) != 1:
        raise ValueError(f"Expected one libarchive DLL, found {archives}")
    copy(archives[0], kit / "bin" / archives[0].name)

    # Preserve MSYS2's native Python layout, including its C extensions.
    py_lib = Path(sys.base_prefix) / "lib" / f"python{sys.version_info.major}.{sys.version_info.minor}"
    shutil.copytree(py_lib, kit / "lib" / py_lib.name,
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "test", "tests", "ensurepip"))
    for sub in ("lib/girepository-1.0", "share/glib-2.0/schemas"):
        shutil.copytree(prefix / sub, kit / sub)
    for library in ("libgtk-3-0.dll", "libgdk-3-0.dll", "libgdk_pixbuf-2.0-0.dll",
                    "libgirepository-1.0-1.dll", "libgirepository-2.0-0.dll",
                    "libpango-1.0-0.dll", "libpangocairo-1.0-0.dll"):
        # Typelibs open these by name even when no .pyd declares the dependency.
        source = prefix / "bin" / library
        if source.is_file():
            copy(source, kit / "bin" / library)

    controller_db = ROOT / "PS2Recomp/ps2xRuntime/third_party/gamecontrollerdb"
    copy(controller_db / "LICENSE", compiler / "licenses/SDL_GameControllerDB.LICENSE")
    fsr_license = ROOT / "PS2Recomp/ps2xRuntime/third_party/amd-fsr/LICENSE"
    if fsr_license.is_file():
        copy(fsr_license, compiler / "licenses/AMD-FSR.LICENSE")
    dependency_closure(root, prefix)

    licenses = compiler / "licenses"
    upstream = {}
    upstream_dir = compiler / "upstream"
    upstream_dir.mkdir()
    for source in sorted((build / "_deps").glob("*-src")):
        if not (source / ".git").is_dir():
            continue
        name = source.name.removesuffix("-src")
        revision = run("git", "-C", source, "rev-parse", "HEAD").strip()
        repository = run("git", "-C", source, "remote", "get-url", "origin").strip()
        upstream[name] = {"repository": repository, "commit": revision}
        selected = ["src", "cmake", "LICENSE", "CMakeLists.txt"] if name == "raylib" else []
        subprocess.run(["git", "-C", str(source), "archive", "--format=tar.gz",
                        "--output", str(upstream_dir / (name + ".tar.gz")),
                        "--prefix=" + name + "/", revision, *selected], check=True)
        for path in source.iterdir():
            if path.is_file() and path.name.upper().startswith(("LICENSE", "LICENCE", "COPYING", "COPYRIGHT")):
                copy(path, licenses / name / path.name)
    (upstream_dir / "sources.json").write_text(json.dumps(upstream, indent=2) + "\n", encoding="utf-8")
    shutil.copytree(prefix / "share/licenses", licenses / "MSYS2")
    packages = run("pacman", "-Q").splitlines()
    (compiler / "packages.txt").write_text(
        "\n".join(f"{line} https://packages.msys2.org/packages/{line.split()[0]}"
                  for line in packages if line.startswith(UCRT_PACKAGE)) + "\n",
        encoding="utf-8",
    )
    write_compiler_manifest(compiler, link_inputs)


def write_compiler_manifest(compiler, link_inputs):
    # Launcher/python/GTK updates need not invalidate the recompiled game.
    kit_packages = (*COMPILER_PACKAGES, "clang", "clang-libs", "llvm-libs", "lld", "ffmpeg")
    versions = run("pacman", "-Q", *(UCRT_PACKAGE + name for name in kit_packages))
    fingerprint = hashlib.sha256(versions.encode("utf-8"))
    helpers = ("tools/desktop/pipeline.py", "tools/build_elf.py", "tools/elfmini.py",
               "tools/funcmap_elf.py", "tools/gen_config.py", "tools/xff.py", "tools/modimage.py",
               "game/scus.toml", "game/sces.toml",
               "tools/windows/compiler_manifest.py", "tools/windows/utf8.manifest")
    for relative in ("bin/ps2_recomp.exe", "toolchain/bin/clang++.exe", "lib/utf8.o", *link_inputs,
                     *("source/" + helper for helper in helpers)):
        fingerprint.update(bytes.fromhex(sha256(compiler / relative)))
    linker_digest = sha256(compiler / LLD_EXECUTABLE)
    fingerprint.update(bytes.fromhex(linker_digest))
    compile_inputs = guest_compile_inputs(compiler)
    fingerprint.update(bytes.fromhex(compile_inputs))
    (compiler / "manifest.json").write_text(json.dumps({
        "build_id": fingerprint.hexdigest()[:24], "link_inputs": link_inputs,
        "guest_compile_inputs": compile_inputs,
        "guest_generator": guest_generator_metadata(compiler / "bin/ps2_recomp.exe"),
        "guest_linker": {"driver": "clang-lld", "sha256": linker_digest},
    }) + "\n", encoding="utf-8")


def write_archive(root):
    (root / "release.json").write_text(json.dumps({
        "version": VERSION, "platform": PLATFORM,
    }) + "\n", encoding="utf-8")
    destination = root.parent
    archive = destination / f"{PRODUCT}-{VERSION}-{PLATFORM}.zip"
    with zipfile.ZipFile(archive, "x", compression=zipfile.ZIP_DEFLATED,
                         compresslevel=5, strict_timestamps=False) as output:
        for path in sorted(root.rglob("*")):
            if not path.is_file():
                continue
            if (path.suffix.casefold() in {".iso", ".7z", ".rar", ".xff", ".elf", ".ps2", ".sotcstate"}
                or path.name.casefold().rstrip(".") in {
                    "nico.dat", "scus_974.72", "sces_533.26", "xab", "xac", "xad", "xae", "complete.json"
                }
                or path.name.startswith(("func_", "vu1rec_"))):
                raise ValueError(f"Unexpected game-derived file in package: {path}")
            output.write(path, path.relative_to(destination).as_posix())
    (archive.with_suffix(".zip.sha256")).write_text(f"{sha256(archive)}  {archive.name}\n", encoding="ascii")
    print(archive, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--destination", type=Path, required=True)
    parser.add_argument("--reuse-compiler", type=Path)
    parser.add_argument("--compiler-sha256")
    parser.add_argument("--compiler-build-id")
    parser.add_argument("--refresh-runtime", action="store_true")
    parser.add_argument("--refresh-recipe", action="store_true")
    parser.add_argument("--refresh-native", action="store_true")
    args = parser.parse_args()
    previous = (args.reuse_compiler, args.compiler_sha256, args.compiler_build_id)
    if any(previous) and not all(previous):
        parser.error("--reuse-compiler, --compiler-sha256 and --compiler-build-id must be supplied together")
    if args.refresh_native and not args.refresh_runtime:
        parser.error("--refresh-native requires --refresh-runtime")
    if args.refresh_runtime and not all(previous):
        parser.error("--refresh-runtime requires a verified previous Windows compiler kit")
    if args.refresh_recipe and (args.refresh_runtime or not all(previous)):
        parser.error("--refresh-recipe requires a verified previous compiler kit with unchanged runtime")
    package(args.build.resolve(), args.prefix.resolve(), args.destination.resolve(), previous if all(previous) else None,
            refresh=args.refresh_runtime, recipe_refresh=args.refresh_recipe, native_refresh=args.refresh_native)
