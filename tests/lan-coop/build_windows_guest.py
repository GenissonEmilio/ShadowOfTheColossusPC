"""Relink a private USA GAMECORE for the Quadratus co-op experiment on Windows."""

import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[2]
GUEST = Path(__file__).resolve().parent / "guest"
OVERRIDE = Path("game/overrides/sotc_overrides.cpp")
BASE_ARCHIVE = "libsotc-windows-base.a"
MODULES = {
    "wander": ("wander.h", "wander.cpp", "installWander"),
    "quadratus": ("quadratus.h", "quadratus.cpp", "installQuadratus"),
    "route": ("route.h", "route.cpp", "installRoute"),
    "camera": ("camera.h", "camera.cpp", "installCamera"),
    "attack": ("quadratus_attack.h", "quadratus_attack.cpp", "installQuadratusAttack"),
}


def file_digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def windows_argv(command):
    shell = ctypes.WinDLL("shell32", use_last_error=True)
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    shell.CommandLineToArgvW.argtypes = (wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int))
    shell.CommandLineToArgvW.restype = ctypes.POINTER(wintypes.LPWSTR)
    kernel.LocalFree.argtypes = (wintypes.HLOCAL,)
    count = ctypes.c_int()
    args = shell.CommandLineToArgvW(command, ctypes.byref(count))
    if not args:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return list(args[:count.value])
    finally:
        kernel.LocalFree(args)


def compile_prefix(database):
    rows = [row for row in json.loads(database.read_text(encoding="utf-8"))
            if Path(row["file"]).name == OVERRIDE.name
            and "sotc-windows-base.dir" in row["command"]]
    if len(rows) != 1:
        raise ValueError("Expected one official host override compile command")
    args = windows_argv(rows[0]["command"])
    flags = args[:args.index("-o")]
    if not Path(flags[0]).is_file() or "-O2" not in flags or "-std=gnu++20" not in flags:
        raise ValueError("Unexpected official Windows host compiler flags")
    return flags


def replace_once(text, pattern, replacement):
    if text.count(pattern) != 1:
        raise ValueError(f"Expected one host override anchor: {pattern}")
    return text.replace(pattern, replacement)


def write_override(source, destination, modules):
    text = source.read_text(encoding="utf-8")
    includes = "\n".join(f'#include "{MODULES[name][0]}"' for name in modules)
    text = replace_once(text, '#include "sotc_achievements.h"',
                        '#include "sotc_achievements.h"\n' + includes)
    calls = "\n".join(
        f"            if (!sotc::lan::qa::{MODULES[name][2]}(runtime))\n"
        f'                std::fputs("[quadratus-qa] {name} installer unavailable\\n", stderr);'
        for name in modules
    )
    setup = "        sotc_achievements::install<sotc_achievements::usa>(runtime);"
    block = ('\n        const char *quadratusQa = std::getenv("SOTC_QA_QUADRATUS");'
             '\n        if (quadratusQa && std::strcmp(quadratusQa, "1") == 0 &&'
             '\n            !std::getenv("PS2X_MODULE_CAPTURE"))'
             '\n        {\n' + calls + '\n        }')
    destination.write_text(replace_once(text, setup, setup + block), encoding="utf-8")


def response_inputs(response, compiler, manifest):
    rows = response.read_text(encoding="utf-8").splitlines()
    start = rows.index("-Wl,--whole-archive")
    libraries = [str((compiler / item).resolve().as_posix()) for item in manifest["link_inputs"]]
    expected = ["-Wl,--whole-archive", f'"{libraries[0]}"', "-Wl,--no-whole-archive",
                "-Wl,--start-group", *(f'"{lib}"' for lib in libraries[1:]), "-Wl,--end-group"]
    if rows[start:] != expected or Path(libraries[0]).name != BASE_ARCHIVE:
        raise ValueError("The link response must belong to the supplied Windows kit")
    object_pattern = re.compile(r'^"([A-Za-z]:/[^"]+/batch-\d{4}\.o)"$')
    matches = [object_pattern.fullmatch(row) for row in rows[:start]]
    if len(matches) != 284 or not all(matches):
        raise ValueError("Expected 284 USA GAMECORE guest object batches")
    objects = [Path(match[1]) for match in matches]
    if len(set(objects)) != 284 or not all(p.is_file() for p in objects):
        raise ValueError("Missing or repeated GAMECORE object batches")
    return rows, start, objects


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--program", type=Path, required=True, help="packaged Windows program directory")
    parser.add_argument("--link-response", type=Path, required=True, help="prepared USA GAMECORE link.rsp")
    parser.add_argument("--compile-commands", type=Path, required=True, help="matching host compile database")
    parser.add_argument("--ar", type=Path, required=True, help="LLVM ar with COFF archive support")
    parser.add_argument("--out", type=Path, required=True, help="a new scratch directory")
    parser.add_argument("--module", action="append", choices=MODULES, required=True)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("this relink command requires Windows")
    if len(args.module) != len(set(args.module)):
        parser.error("modules must be selected once each")
    selected = set(args.module)
    if "quadratus" in selected and "wander" not in selected:
        parser.error("quadratus requires the wander module")
    if "camera" in selected and "quadratus" not in selected:
        parser.error("camera requires the quadratus module")
    if "attack" in selected and "quadratus" not in selected:
        parser.error("attack requires the quadratus module")
    modules = [name for name in MODULES if name in selected]
    program = args.program.resolve(strict=True)
    compiler = program / "compiler"
    base = compiler / "lib" / BASE_ARCHIVE
    source = ROOT / OVERRIDE
    if source.read_text(encoding="utf-8") != (compiler / "source" / OVERRIDE).read_text(encoding="utf-8"):
        raise ValueError("The experiment must use the stock source from the compiler kit")
    manifest_path = compiler / "manifest.json"
    original_response = args.link_response.resolve(strict=True)
    manifest = json.loads(manifest_path.read_bytes())
    rows, start, objects = response_inputs(original_response, compiler, manifest)
    stamps = [obj.with_suffix(".key") for obj in objects]
    verified_inputs = (manifest_path, original_response, base, *objects, *stamps)
    flags = compile_prefix(args.compile_commands.resolve(strict=True))
    ar = args.ar.resolve(strict=True)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    qa_sources = out / "guest"
    qa_sources.mkdir()
    shutil.copy2(GUEST.parent / "lan_coop.h", out / "lan_coop.h")
    for name in modules:
        for file in MODULES[name][:2]:
            shutil.copy2(GUEST / file, qa_sources / file)
    digests = {path: file_digest(path) for path in verified_inputs}
    report = {"status": "building", "modules": modules, "kit_build": manifest["build_id"],
              "stock_archive_sha256": digests[base],
              "manifest_sha256": digests[manifest_path], "stock_response_sha256": digests[original_response],
              "objects": {p.name: digests[p] for p in objects},
              "cache_keys": {p.name: digests[p] for p in stamps},
              "qa_source_sha256": {path.name: file_digest(path) for path in sorted(qa_sources.iterdir())}}
    timeline = time.perf_counter()
    system = Path(os.environ["SystemRoot"])
    env = {key: value for key, value in os.environ.items()
           if not key.upper().startswith(("SOTC_", "PS2X_", "PYTHON"))}
    tc = compiler / "toolchain"
    env["PATH"] = os.pathsep.join(map(str, (Path(flags[0]).parent, tc / "bin", system / "System32", system)))

    with (out / "build.log").open("w", encoding="utf-8") as log:
        def run(command, *, output=False, environment=env):
            command = [str(arg) for arg in command]
            print(subprocess.list2cmdline(command), file=log, flush=True)
            kwargs = dict(cwd=out, env=environment, creationflags=subprocess.CREATE_NO_WINDOW)
            if output:
                return subprocess.check_output(command, stderr=log, text=True, **kwargs)
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, **kwargs)

        extra = []
        local_source = out / source.name
        local_object = out / f"{source.name}.obj"
        write_override(source, local_source, modules)
        flags += ["-iquote", ROOT / OVERRIDE.parent, "-iquote", qa_sources]
        run([*flags, "-c", local_source, "-o", local_object])
        for name in modules:
            module = qa_sources / MODULES[name][1]
            obj = out / module.with_suffix(".o").name
            run([*flags, "-c", module, "-o", obj])
            extra.append(obj)

        private_base = out / BASE_ARCHIVE
        original_members = run([ar, "t", base], output=True)
        if original_members.splitlines().count(local_object.name) != 1:
            raise ValueError("Unexpected base archive member list")
        shutil.copy2(base, private_base)
        run([ar, "r", private_base, local_object])
        if run([ar, "t", private_base], output=True) != original_members:
            raise ValueError("Private base changed unrelated archive members")

        rows[start + 1] = f'"{private_base.as_posix()}"'
        rows[start:start] = [f'"{obj.as_posix()}"' for obj in extra]
        response = out / "quadratus-link.rsp"
        response.write_text("\n".join(rows) + "\n", encoding="utf-8")
        sys.dont_write_bytecode = True
        sys.path.insert(0, str(program / "desktop"))
        from pipeline import COMPILER_ENV_OVERRIDES, LINKER_ENV_OVERRIDES, Pipeline
        link_env = {key: value for key, value in env.items()
                    if key.upper() not in COMPILER_ENV_OVERRIDES | LINKER_ENV_OVERRIDES}
        link_env["PATH"] = os.pathsep.join(map(str, (tc / "bin", system / "System32", system)))
        pipeline = Pipeline(program, out / "unused-link-context", link_env)
        if pipeline.verified_guest_linker() != "clang-lld":
            raise ValueError("Expected the verified Clang/LLD toolchain from the kit")
        flags, _ = pipeline.compiler_flags([], optimization="-O1")
        executable = out / "quadratus-qa.exe"
        link_started = time.perf_counter()
        run([pipeline.clang, "--no-default-config", "--target=x86_64-w64-windows-gnu",
             "-stdlib=libstdc++", "--rtlib=libgcc", "--unwindlib=libgcc", "-fuse-ld=lld",
             "--ld-path=" + str(tc / "bin/ld.lld.exe"), *flags[1:], "-Wl,--threads=2",
             "@" + str(response), "-static-libstdc++", "-static-libgcc", compiler / "lib/utf8.o",
             "-Wl,--stack,8388608", "-lwinmm", "-lgdi32", "-lopengl32", "-lshell32", "-lole32",
             "-luuid", "-lws2_32", "-pthread", "-o", executable], environment=link_env)
    if any(expected != file_digest(path) for path, expected in digests.items()):
        raise RuntimeError("The shared kit or guest cache changed during the relink")
    report.update(status="passed", guest_objects_reused=len(objects), executable=str(executable),
                  executable_sha256=file_digest(executable),
                  link_seconds=round(time.perf_counter() - link_started, 3),
                  total_seconds=round(time.perf_counter() - timeline, 3))
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{report['guest_objects_reused']} GAMECORE objects reused, build {report['total_seconds']}s")
    print(executable)


if __name__ == "__main__":
    main()
