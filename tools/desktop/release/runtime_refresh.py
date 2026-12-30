"""Refresh desktop host archives while retaining the published guest kit."""
import argparse
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools" / part) for part in ("desktop", "linux")]
from build_base import build_base
from build_input_tool import build_input_tool
from compile_inputs import file_sha256, guest_compile_inputs, guest_generator_metadata, raw_guest_compile_inputs

BASE_TAG = "v1.2.32"
BASE_COMMIT = "ceaab0042d005dd0c93e6dee20f28482fa3563cd"
BASE_SHA256 = {
    "linux-x86_64": "c7e08b28c9b1de502751987770c3f8da3056fe1ce51b5c3a68226980432a0c47",
    "windows-x86_64": "254e575d3fd69d79342710e38b1b228e190d3014dc10766b54a9ca369929f67c",
}
BASE_RAW_GUEST_INPUTS = {
    "linux-x86_64": "e3fcc3d1a2c50619fa7563658ad6825f4c74fc6a4a3f4f7629fa8af8b758c889",
    "windows-x86_64": "0462c536ba5c20a4197fd52cdf22b9e821b3e38a90d4047292b5837365e519d3",
}
BASE_IDS = {"linux-x86_64": "7c9a3e03efdee35c4e308dcb", "windows-x86_64": "a764c89bd0376f8f77af42c0"}
RUNTIME = "lib/libps2_runtime.a"
IOP = "lib/libps2_iop.a"
BASE_LIBRARIES = {"linux-x86_64": "lib/libbase.a", "windows-x86_64": "lib/libsotc-windows-base.a"}
SOURCES = {"PS2Recomp/ps2xRuntime/src/lib/" + name for name in (
    "desktop_video.cpp", "ps2_runtime.cpp", "native/native_renderer_gl.cpp",
    "native/vulkan/vk_backend.cpp", "state_manager.cpp", "ps2_runtime_state.inc",
)}
RENDERER_HEADER = "PS2Recomp/ps2xRuntime/include/runtime/native_renderer.h"
STATE_HEADER = "PS2Recomp/ps2xRuntime/include/runtime/state_manager.h"
RUNTIME_SOURCES = SOURCES | {RENDERER_HEADER, STATE_HEADER} | {"PS2Recomp/ps2xRuntime/src/lib/" + name for name in (
    "desktop_frame_pacing.h", "native/shared_presentation_slot.h", "native/native_backend.h",
    "native/vulkan/vk_fullscreen_effects.cpp", "native/vulkan/shaders/effects.frag", "native/vulkan/shaders/native_effects_spv.h",
    "native/native_renderer.cpp", "native/native_renderer_metal.mm",
    "native/vulkan/vk_recorded_draw.h", "native/vulkan/vk_desktop_render_worker.h",
    "native/vulkan/shaders/native_geometry_layout.h",
)}
IOP_SOURCES = {"PS2Recomp/ps2xIOP/src/native/" + name for name in ("sound_mixer.cpp", "sound_mixer.h")}
BASE_SOURCES = {"game/overrides/" + name for name in (
    "sotc_native.cpp", "sotc_shadow_volume.h", "sotc_widescreen.cpp", "sotc_texture_mods.h", "sotc_texture_dds.h", "sotc_texture_bc7.h",
)} | {RENDERER_HEADER, "PS2Recomp/ps2xRuntime/src/lib/native/native_backend.h"}
INPUT_SOURCES = {"tools/linux/controller_profile.h", "tools/linux/input_tool.cpp"}
HOST_SOURCES = RUNTIME_SOURCES | IOP_SOURCES | BASE_SOURCES | INPUT_SOURCES
SUPPORT = {"tools/desktop/compile_inputs.py", "tools/desktop/release/runtime_refresh.py",
           "tools/desktop/release/select_compiler.py", "tools/windows/package.py",
           "tools/linux/build.sh", "tools/linux/build_base.py", "tools/linux/build_input_tool.py",
           "tools/linux/prepare_compiler.py", "tools/linux/test_gamepad_mapping.py",
           "tools/linux/test_renderer_states.sh",
           "tools/linux/stage_source.py", "tools/linux/test_mpeg_cd_drain.sh",
           "tools/linux/test_campaign_graphics.sh", "tools/linux/test_skinned_multipass.sh",
           "tools/linux/test_shadow_volume.sh", "tests/native/shadow_volume.cpp",
           "tests/native/mpeg_cd_drain.cpp", "tests/native/campaign_graphics.cpp",
           "tests/native/skinned_multipass.cpp", "PS2Recomp/ps2xIOP/tests/native_sound_mixer_tests.cpp"}
# The desktop archives also carry the corresponding source for the Android app.
SUPPORT |= {
    "PS2Recomp/android/README.md",
    "PS2Recomp/android/app/build.gradle",
    "PS2Recomp/android/app/src/androidTest/java/com/genisson/sotc/ControlsInstrumentation.java",
    "PS2Recomp/android/app/src/androidTest/java/com/genisson/sotc/GameOptionsInstrumentation.java",
    "PS2Recomp/android/app/src/androidTest/java/com/genisson/sotc/LauncherSettingsInstrumentation.java",
    "PS2Recomp/android/app/src/main/java/com/genisson/sotc/GameMenu.java",
    "PS2Recomp/android/app/src/main/java/com/genisson/sotc/GraphicsRenderer.java",
    "PS2Recomp/android/app/src/main/java/com/genisson/sotc/LauncherGraphicsSettings.java",
    "PS2Recomp/android/app/src/main/java/com/genisson/sotc/TouchControlsView.java",
    "PS2Recomp/android/app/src/main/java/com/genisson/sotc/TouchInputState.java",
    "tests/android/TouchInputStateTest.java",
    "tests/native/frame_output.cpp",
    "tests/native/renderer_colours.cpp",
    "tests/native/vulkan_smoke.cpp",
    "tests/native/widescreen.cpp",
} | {
    f"PS2Recomp/android/app/src/main/res/{locale}/{resource}.xml"
    for locale in ("values", "values-en", "values-es", "values-ja")
    for resource in ("strings", "game_options")
}



def supports_refresh(inputs):
    return SOURCES <= set(inputs) <= HOST_SOURCES | SUPPORT


def comparable_source(path):
    if path.is_file():
        data = path.read_bytes()
        return data if b"\0" in data else data.replace(b"\r\n", b"\n")


def changed_host_sources(compiler):
    sources = compiler / "source"
    changed = {relative for relative in HOST_SOURCES
               if comparable_source(ROOT / relative) != comparable_source(sources / relative)}
    if not SOURCES <= changed:
        raise ValueError(f"Prior source does not match the {BASE_TAG} runtime refresh")
    return changed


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
    if (manifest["build_id"] != BASE_IDS[system]
            or guest_generator_metadata(generator) != manifest["guest_generator"]
            or raw_guest_compile_inputs(compiler) != BASE_RAW_GUEST_INPUTS[system]):
        raise ValueError("Prior guest compiler inputs or generator mismatch")
    changed = changed_host_sources(compiler)
    runtime = production_runtime(compiler, build, system, prefix)
    archives = {RUNTIME: runtime}
    if changed & BASE_SOURCES:
        base = BASE_LIBRARIES[system]
        archives[base] = build / "desktop-windows" / Path(base).name if system == "windows-x86_64" else None
    if changed & IOP_SOURCES:
        archives[IOP] = build / "ps2xIOP" / Path(IOP).name
    if any(manifest["link_inputs"].count(archive) != 1 for archive in archives):
        raise ValueError(f"Missing host archive in the published {BASE_TAG} manifest")

    sources = changed | SUPPORT
    windows = system == "windows-x86_64"
    identity = hashlib.sha256(b"sotc-desktop-runtime-v1\0" + bytes.fromhex(manifest["build_id"]))
    with tempfile.TemporaryDirectory(prefix=".host-refresh-", dir=compiler) as folder:
        pending = Path(folder)
        (pending / "lib").mkdir()
        for archive, library in archives.items():
            replacement = pending / archive
            if library is None:
                build_base(ROOT, build, replacement)
            else:
                shutil.copy2(library, replacement)
            digest = file_sha256(replacement)
            if digest == file_sha256(compiler / archive):
                raise ValueError(f"Host archive was not updated: {archive}")
            identity.update(bytes.fromhex(digest))

        input_tool = None
        if changed & INPUT_SOURCES:
            input_tool = "bin/" + ("sotc-input-tool.exe" if windows else "sotc-input-tool")
            (pending / "bin").mkdir()
            if windows:
                shutil.copy2(build / "desktop-windows" / Path(input_tool).name, pending / input_tool)
            else:
                build_input_tool(ROOT, build, pending / input_tool)
            if file_sha256(pending / input_tool) == file_sha256(compiler / input_tool):
                raise ValueError(f"Host tool was not updated: {input_tool}")

        for relative in sources:
            dest = pending / "source" / relative
            dest.parent.mkdir(parents=True, exist_ok=True)
            # Match each official archive even with a differently configured checkout.
            if "/Kernel/Stubs/" in relative:
                data = (ROOT / relative).read_bytes().replace(b"\r\n", b"\n")
                dest.write_bytes(data.replace(b"\n", b"\r\n") if windows else data)
            elif relative in {RENDERER_HEADER, STATE_HEADER}:
                # Host-only headers in the guest include tree must have stable bytes
                # regardless of Git's checkout settings.
                dest.write_bytes(comparable_source(ROOT / relative))
            else:
                shutil.copy2(ROOT / relative, dest)
        manifest["build_id"] = identity.hexdigest()[:24]
        manifest.pop("compatible_build_ids", None)
        (pending / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

        # Restore the extracted kit if validation or a file replacement fails.
        with ExitStack() as rollback:
            def install(relative):
                dest = compiler / relative
                if dest.exists():
                    saved = pending / ".previous" / relative
                    saved.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(dest, saved)
                    rollback.callback(saved.replace, dest)
                else:
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    rollback.callback(dest.unlink, missing_ok=True)
                (pending / relative).replace(dest)

            for relative in sorted(sources):
                install("source/" + relative)
            if guest_compile_inputs(compiler) != expected:
                raise ValueError("Runtime refresh changed guest compiler inputs")
            for archive in archives:
                install(archive)
            if input_tool:
                install(input_tool)
            install("manifest.json")
            rollback.pop_all()
    refreshed = [*archives, *([input_tool] if input_tool else [])]
    print(f"Refreshed {system} runtime {manifest['build_id']} ({', '.join(refreshed)}), "
          f"guest input fingerprint {expected}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("compiler", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("system", choices=BASE_SHA256)
    parser.add_argument("--prefix", type=Path)
    args = parser.parse_args()
    refresh_runtime(args.compiler, args.build, args.system, prefix=args.prefix)
