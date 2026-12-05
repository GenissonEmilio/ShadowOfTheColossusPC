#!/usr/bin/env python3
"""Exercise cross-kit object reuse with a relocated toolchain and synthetic guest code."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "desktop"))
from compile_inputs import guest_compile_inputs, guest_generator_metadata
from pipeline import GENERATED_HEADER_PREFIX, STAGE_COUNT, WINDOWS, Pipeline, executable_name


def check_packaged_digest(program, scratch):
    manifest = json.loads((program / "compiler/manifest.json").read_text(encoding="utf-8"))
    if "guest_compile_inputs" not in manifest:
        return  # Launcher-only packages can still carry a legacy kit.

    source = scratch / "packaged-input-probe"
    tools = source / "tools"
    tools.mkdir(parents=True)
    data = scratch / "input-probe-profile"
    marker = scratch / "verified-inputs"
    (tools / "gen_config.py").write_text('''
import os
from pathlib import Path
import sys
from pipeline import Pipeline

program, data, marker = map(Path, sys.argv[1:4])
pipeline = Pipeline(program, data, os.environ)
digest = pipeline.shared_compile_inputs()
if not digest or digest != pipeline.manifest["guest_compile_inputs"]:
    raise ValueError("Packaged launcher could not verify the compiler inputs")
marker.write_text(digest, encoding="ascii")
''', encoding="utf-8")
    launcher = program / executable_name("ShadowOfTheColossusPC")
    command = [launcher, "--pipeline-helper", source, "gen_config", program, data, marker]
    if WINDOWS:
        command += ["--data-dir", data, "--screenshot", scratch / "unused.png"]
    subprocess.run(command, cwd=scratch, check=True, timeout=60)
    assert marker.read_text(encoding="ascii") == manifest["guest_compile_inputs"]


def check_cache(program, scratch, runtime_header, libraries):
    profile = scratch / "Perfil do jogador 文字"
    manifest = {
        "guest_compile_inputs": guest_compile_inputs(program / "compiler"),
        "guest_generator": guest_generator_metadata(program / "compiler/bin" / executable_name("ps2_recomp")),
        "link_inputs": [(libraries / name).relative_to(program / "compiler").as_posix()
                        for name in ("empty.a", "runtime.o")],
    }
    (libraries / "empty.a").write_bytes(b"!<arch>\n")
    env = dict(os.environ, SOTC_BUILD_JOBS="1", SOTC_BUILD_CLANG="1", SOTC_BUILD_PCH="1",
               TMPDIR=str(scratch), TEMP=str(scratch), TMP=str(scratch))
    # Windows CI already puts the original kit on PATH. Model two installs
    # with the same inherited host PATH and a different bundled prefix.
    original_bin = os.path.normcase(os.path.normpath(program / "compiler/toolchain/bin"))
    env["PATH"] = os.pathsep.join(entry for entry in env.get("PATH", "").split(os.pathsep)
                                 if os.path.normcase(os.path.normpath(entry)) != original_bin)

    def toolchain_env(kit):
        bin_dir = kit / "compiler/toolchain/bin"
        return dict(env, PATH=str(bin_dir) + os.pathsep + env.get("PATH", ""))

    def build_runtime(value, kit=program):
        source = scratch / "runtime.cpp"
        source.write_text(f'extern "C" int runtime_value() {{ return {value}; }}\n', encoding="utf-8")
        flags = ["--target=x86_64-w64-windows-gnu"] if WINDOWS else []
        toolchain = kit / "compiler/toolchain"
        clang = toolchain / "bin" / ("clang++.exe" if WINDOWS else "clang++")
        compile_env = dict(toolchain_env(kit), LD_LIBRARY_PATH=str(toolchain / "lib"))
        runtime = kit / "compiler" / manifest["link_inputs"][1]
        runtime.unlink(missing_ok=True)  # Leave the source of any hard link intact.
        subprocess.run([clang, *flags, "-c", source, "-o", runtime],
                       env=compile_env, cwd=scratch, check=True)

    def prepare(build_id, *, opt=True, clang=True, pch=True, cpp=0, shadow=False,
                angle=False, fallback=False, date_macro=False, all_stages=False,
                kit=program, data=profile, file_markers=False, legacy=False, expected_builds):
        # Generate a distinct kit identity without touching the relocated kit's
        # manifest. The cache code independently fingerprints its files on disk.
        kit_manifest = {**manifest, "build_id": build_id}
        if legacy:
            # An unexpected fingerprint keeps the v1 key and compile flags.
            kit_manifest["guest_compile_inputs"] = "0" * 64
        if angle:
            # The manifest still advertises quoted headers, as if only the
            # recompiler had been replaced by a legacy build.
            kit_manifest["guest_generator"] = {**manifest["guest_generator"], "sha256": "0" * 64}
        with patch("pipeline.json.loads", return_value=kit_manifest):
            pipeline = Pipeline(kit, data, dict(toolchain_env(kit), SOTC_BUILD_CLANG=str(int(clang)),
                                               SOTC_BUILD_PCH=str(int(pch))))
        stage = pipeline.work / "gamecore"
        commands = []
        real_run = pipeline.run

        def run(command, cwd=None, env=None):
            if Path(command[0]) == pipeline.tool("ps2_recomp"):
                output = Path(cwd) / "output"
                output.mkdir()
                (output / "ps2_recompiled_functions.h").write_text("constexpr int generated_function = 1;\n",
                                                                   encoding="utf-8")
                (output / "ps2_recompiled_stubs.h").write_text("constexpr int generated_stub = -1;\n",
                                                               encoding="utf-8")
                if shadow:
                    (output / "sotc-guest-cache-ci.hpp").write_text(
                        "inline int header_value() { return 7; }\n", encoding="utf-8")
                guest = GENERATED_HEADER_PREFIX + '''
#include <cstdio>
#include <sotc-guest-cache-ci.hpp>
#include "ps2_recompiled_functions.h"
#include "ps2_recompiled_stubs.h"
extern "C" int runtime_value();
int main() {
#ifdef __OPTIMIZE__
    constexpr int optimized = 1;
#else
    constexpr int optimized = 0;
#endif
    const int value = runtime_value() + CPP_MARKER + generated_function + generated_stub;
    std::printf("%d %d %d\\n%s\\n", value, header_value(), optimized, __FILE__);
    FILE_MARKER
}
'''.replace("CPP_MARKER", str(cpp)).replace(
                    "FILE_MARKER", r'std::puts(header_file());' if file_markers else "")
                if angle:
                    for header in ("ps2_recompiled_functions.h", "ps2_recompiled_stubs.h"):
                        guest = guest.replace(f'#include "{header}"', f"#include <{header}>")
                if date_macro:
                    guest += "\nconst char *build_date = __DATE__;\n"
                (output / "fixture.cpp").write_text(guest, encoding="utf-8")
                return
            commands.append(command)
            if fallback and "-c" in command and "-include-pch" in command:
                raise subprocess.CalledProcessError(1, command)
            real_run(command, cwd=cwd, env=env)

        def stages(disc, precompiled, final_header=None, *, compile_inputs=None):
            assert compile_inputs, "Shared cache did not verify the actual compiler inputs"
            if all_stages:
                for step, name in enumerate(("boot", "kernel", "manager"), 1):
                    folder = pipeline.work / name
                    folder.mkdir()
                    pipeline.stage(folder, step=step, precompiled=precompiled, compile_inputs=compile_inputs)
            stage.mkdir()
            pipeline.stage(stage, step=STAGE_COUNT if opt else STAGE_COUNT - 1, precompiled=final_header,
                           compile_inputs=compile_inputs)

        with (patch.object(pipeline, "run", side_effect=run), patch.object(pipeline, "generate_boot"),
              patch.object(pipeline, "prepare_stages", side_effect=stages)):
            game = pipeline.prepare(scratch)
        compiled = [command for command in commands if "-c" in command]
        assert len(compiled) == expected_builds, pipeline.log.read_text(encoding="utf-8")
        if compiled:
            assert Path(compiled[0][0]).name.startswith("clang++" if clang else "g++"), compiled
        links = [command for command in commands if "-static-libgcc" in command]
        headers = [command for command in commands if "c++-header" in command]
        assert len(links) == (STAGE_COUNT if all_stages else 1), commands
        if all_stages:
            final_optimization = "-O1" if clang else "-O2"
            assert len(headers) == 2 and "-O0" in headers[0] and final_optimization in headers[1], headers
        if (shadow or angle) and pch and expected_builds:
            assert len(headers) == 1 and Path(headers[0][-1]).parent.name == "output", headers
        assert game.parent == stage
        assert json.loads((pipeline.work / "complete.json").read_text())["build_id"] == build_id
        return subprocess.check_output([game], env=toolchain_env(kit), text=True, encoding="utf-8").splitlines()

    build_runtime(10)
    first = prepare("fixture-a", legacy=True, expected_builds=1)
    assert first[0] == "10 1 1", first

    build_runtime(20)
    second = prepare("fixture-b", expected_builds=0)
    assert second == ["20 1 1", first[1]], second

    # Relocation keeps the same profile and generated sources. Use two
    # physical bundle roots and a different runtime object in the second kit.
    moved = scratch / "Kit movido 文字"

    def link_or_copy(source, destination):
        try:
            os.link(source, destination)
        except OSError:
            shutil.copy2(source, destination)

    shutil.copytree(program / "compiler", moved / "compiler", symlinks=True, copy_function=link_or_copy)
    assert guest_compile_inputs(moved / "compiler") == manifest["guest_compile_inputs"]
    build_runtime(30, moved)
    relocation_profile = scratch / "Perfil realocado 文字"
    rollback_objects = relocation_profile / "guest-objects-v1/scus/clang/gamecore/objects"
    rollback_objects.mkdir(parents=True)
    rollback_object = rollback_objects / "batch-0000.o"
    rollback_object.write_bytes(b"previous O2 object")
    original = prepare("fixture-portable-original", data=relocation_profile, file_markers=True,
                       expected_builds=1)
    assert rollback_object.read_bytes() == b"previous O2 object"
    assert original[0] == "20 1 1" and original[1].replace("\\", "/").endswith("/output/fixture.cpp"), original
    header_path = original[2].replace("\\", "/")
    assert header_path == "/sotc-compiler/" + runtime_header.relative_to(program / "compiler").as_posix(), original
    relocated_object = relocation_profile / "guest-objects-v1/scus/clang/gamecore-o1/objects/batch-0000.o"
    relocated_key = relocated_object.with_suffix(".key")
    original_object, original_key = relocated_object.read_bytes(), relocated_key.read_bytes()
    reused = prepare("fixture-portable-moved", kit=moved, data=relocation_profile, file_markers=True,
                     expected_builds=0)
    assert reused == ["30 1 1", *original[1:]], reused
    assert relocated_object.read_bytes() == original_object
    assert relocated_key.read_bytes() == original_key

    relocated_key.unlink()
    rebuilt = prepare("fixture-portable-moved-fresh", kit=moved, data=relocation_profile, file_markers=True,
                      expected_builds=1)
    assert rebuilt == reused, rebuilt
    assert relocated_object.read_bytes() == original_object
    moved_header = moved / runtime_header.relative_to(program)
    moved_header.unlink()
    moved_header.write_text(
        "inline int header_value() { return 3; }\n"
        "inline const char *header_file() { return __FILE__; }\n", encoding="utf-8")
    changed = prepare("fixture-portable-moved-header", kit=moved, data=relocation_profile, file_markers=True,
                      expected_builds=1)
    assert changed[0] == "30 3 1" and changed[1].replace("\\", "/") == original[1].replace("\\", "/"), changed

    # Modify a live include while preserving the packaging metadata. This
    # catches an unsafe cache implementation trusting the manifest alone.
    runtime_header.write_text("inline int header_value() { return 2; }\n", encoding="utf-8")
    assert prepare("fixture-header", expected_builds=1) == ["20 2 1", first[1]]
    assert prepare("fixture-flags", opt=False, expected_builds=1) == ["20 2 0", first[1]]

    cached = profile / "guest-objects-v1/scus/clang/gamecore-o1/objects/batch-0000.o"
    cached.write_bytes(b"damaged object")
    assert prepare("fixture-repair", opt=False, expected_builds=1) == ["20 2 0", first[1]]
    assert prepare("fixture-no-pch", opt=False, pch=False, expected_builds=1) == ["20 2 0", first[1]]

    assert prepare("fixture-cpp", opt=False, pch=False, cpp=1, expected_builds=1) == ["21 2 0", first[1]]
    assert prepare("fixture-shadow", opt=False, cpp=1, shadow=True,
                   expected_builds=1) == ["21 7 0", first[1]]
    assert prepare("fixture-fallback", fallback=True, expected_builds=2) == ["20 2 1", first[1]]
    assert prepare("fixture-pch-retry", expected_builds=1) == ["20 2 1", first[1]]
    assert prepare("fixture-angle", angle=True, expected_builds=1) == ["20 2 1", first[1]]
    assert prepare("fixture-angle-warm", angle=True, expected_builds=0) == ["20 2 1", first[1]]

    for build_id in ("fixture-date", "fixture-date-again"):
        assert prepare(build_id, pch=False, date_macro=True, expected_builds=2) == ["20 2 1", first[1]]
        assert "date-time" in (profile / "last-prepare.log").read_text(encoding="utf-8")
        assert not cached.with_suffix(".key").exists(), "A time-dependent object was stamped for reuse"

    gcc = prepare("fixture-gcc", opt=False, clang=False, pch=False, expected_builds=1)
    assert gcc[0] == "20 2 0", gcc
    assert prepare("fixture-gcc-warm", opt=False, clang=False, pch=False, expected_builds=0) == gcc
    assert prepare("fixture-four-stages", cpp=2, all_stages=True, expected_builds=STAGE_COUNT) == ["22 2 1", first[1]]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--program", type=Path, required=True)
    program = parser.parse_args().program.resolve()
    runtime_header = (program / "compiler/source/PS2Recomp/ps2xRuntime/include/sotc-guest-cache-ci.hpp")
    with (tempfile.TemporaryDirectory(prefix="sotc-cache-edição-") as temporary,
          tempfile.TemporaryDirectory(prefix=".sotc-cache-ci-", dir=program / "compiler/lib") as libraries):
        check_packaged_digest(program, Path(temporary))
        try:
            with runtime_header.open("x", encoding="utf-8") as stream:
                stream.write("inline int header_value() { return 1; }\n"
                             "inline const char *header_file() { return __FILE__; }\n")
        except FileExistsError:
            raise ValueError(f"The test requires an unused fixture header path: {runtime_header}") from None
        try:
            check_cache(program, Path(temporary), runtime_header, Path(libraries))
        finally:
            runtime_header.unlink()
    print("Real guest object cache, relink, invalidation and corruption checks passed")


if __name__ == "__main__":
    main()
