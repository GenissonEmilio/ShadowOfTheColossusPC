import hashlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/desktop/release"))
import select_compiler as selector

LINUX, WINDOWS = selector.SYSTEMS
TAG = "v1.2.13"
BUILD_ID = "a" * 24


class Download(io.BytesIO):
    status = 200
    headers = {}

    def geturl(self):
        return "https://release-assets.githubusercontent.com/example"


def package_bytes(system, tag=TAG):
    files = {"release.json": {"version": tag[1:], "platform": system},
             "compiler/manifest.json": {"build_id": BUILD_ID}}
    result = io.BytesIO()
    if system == WINDOWS:
        with zipfile.ZipFile(result, "w") as package:
            for name, value in files.items():
                package.writestr(f"{selector.NAME}/{name}", json.dumps(value))
    else:
        with tarfile.open(fileobj=result, mode="w:gz") as package:
            for name, value in files.items():
                content = json.dumps(value).encode()
                member = tarfile.TarInfo(f"{selector.NAME}/{name}")
                member.size = len(content)
                package.addfile(member, io.BytesIO(content))
    return result.getvalue()


def release(system, payload, tag=TAG):
    ext = "zip" if system == WINDOWS else "tar.gz"
    name = f"{selector.NAME}-{tag[1:]}-{system}.{ext}"
    return {"tag_name": tag, "prerelease": False, "draft": False, "assets": [
        {"name": name, "size": len(payload), "digest": "sha256:" + hashlib.sha256(payload).hexdigest(),
         "state": "uploaded",
         "browser_download_url": f"https://github.com/{selector.REPOSITORY}/releases/download/{tag}/{name}"}
    ]}


class StableCompilerTests(unittest.TestCase):
    def test_automatically_selects_official_release_on_each_platform(self):
        for platform in (LINUX, WINDOWS):
            payload = package_bytes(platform)
            metadata = release(platform, payload)
            with (self.subTest(platform=platform), tempfile.TemporaryDirectory() as folder,
                  patch.object(selector, "official_release", return_value=metadata) as get_release,
                  patch.object(selector, "git") as git, patch.object(selector, "changed_inputs", return_value=[]),
                  patch("updates.urlopen", return_value=Download(payload))):
                archive = Path(folder) / "previous-package"
                self.assertEqual(selector.select(platform, archive), {
                    "COMPILER_VERSION": TAG, "COMPILER_SHA256": hashlib.sha256(payload).hexdigest(),
                    "COMPILER_BUILD_ID": BUILD_ID,
                })
                self.assertEqual(archive.read_bytes(), payload)
                get_release.assert_called_once_with(None)
                self.assertEqual(git.call_args.args[-1], f"refs/tags/{TAG}")

    def test_skips_download_on_native_change_and_rejects_incompatible_manual_request(self):
        payload = package_bytes(LINUX)
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(selector, "official_release", return_value=release(LINUX, payload)),
              patch.object(selector, "git"), patch.object(selector, "changed_inputs", return_value=["game/new.cpp"]),
              patch.object(selector, "download") as download):
            archive = Path(folder) / "previous-package"
            self.assertIsNone(selector.select(LINUX, archive))
            with self.assertRaisesRegex(ValueError, "Compiler inputs changed"):
                selector.select(LINUX, archive, tag=TAG, digest=hashlib.sha256(payload).hexdigest(),
                                build_id=BUILD_ID)
            download.assert_not_called()

    def test_recipe_refresh_requires_opt_in_exact_archive_and_compatible_changes(self):
        tag = selector.RECIPE_BASE_TAG
        for platform in (LINUX, WINDOWS):
            payload = package_bytes(platform, tag)
            release_data = release(platform, payload, tag)
            digest = hashlib.sha256(payload).hexdigest()
            with (self.subTest(platform=platform), tempfile.TemporaryDirectory() as folder,
                  patch.object(selector, "official_release", return_value=release_data),
                  patch.object(selector, "VERSION", selector.RECIPE_VERSION),
                  patch.object(selector, "git", return_value=selector.RECIPE_BASE_COMMIT) as git,
                  patch.object(selector, "changed_inputs", return_value=[selector.PIPELINE]) as inputs,
                  patch("updates.urlopen", return_value=Download(payload))):
                archive = Path(folder) / "previous-package"
                self.assertIsNone(selector.select(platform, archive))
                with self.assertRaisesRegex(ValueError, "exact published"):
                    selector.select(platform, archive, allow_recipe_refresh=True)
                with patch.dict(selector.RECIPE_BASE_SHA256, {platform: digest}):
                    git.return_value = "another commit"
                    with self.assertRaisesRegex(ValueError, "exact published"):
                        selector.select(platform, archive, allow_recipe_refresh=True)
                    git.return_value = selector.RECIPE_BASE_COMMIT
                    inputs.return_value.append("game/new.cpp")
                    with self.assertRaisesRegex(ValueError, "Compiler inputs changed outside"):
                        selector.select(platform, archive, allow_recipe_refresh=True)
                    self.assertFalse(archive.exists())
                    inputs.return_value.pop()
                    if platform == LINUX:
                        inputs.return_value.append("tools/linux/test_guest_object_cache.py")

                    result = selector.select(platform, archive, allow_recipe_refresh=True)
                self.assertEqual(result["COMPILER_REFRESH_RECIPE"], "true")
                self.assertNotIn("COMPILER_REFRESH_RUNTIME", result)
                self.assertEqual(result["COMPILER_BUILD_ID"], BUILD_ID)
                self.assertEqual(archive.read_bytes(), payload)

    def test_rejects_corrupted_download_before_staging_it(self):
        payload = package_bytes(WINDOWS)
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(selector, "official_release", return_value=release(WINDOWS, payload)),
              patch.object(selector, "git"), patch.object(selector, "changed_inputs", return_value=[]),
              patch("updates.urlopen", return_value=Download(b"x" + payload[1:]))):
            archive = Path(folder) / "previous-package"
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                selector.select(WINDOWS, archive)
            self.assertEqual(list(Path(folder).iterdir()), [])

    def test_windows_runtime_refresh_keeps_the_prior_compiler_only_for_supported_sources(self):
        payload = package_bytes(WINDOWS)
        paths = [*selector.WINDOWS_RUNTIME_SOURCES, "tools/windows/package.py"]
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(selector, "official_release", return_value=release(WINDOWS, payload)),
              patch.object(selector, "git"), patch.object(selector, "changed_inputs", return_value=paths),
              patch("updates.urlopen", return_value=Download(payload))):
            archive = Path(folder) / "prior.zip"
            result = selector.select(WINDOWS, archive)
            self.assertEqual(result["COMPILER_REFRESH_RUNTIME"], "true")
            self.assertEqual(result["COMPILER_BUILD_ID"], BUILD_ID)
            self.assertEqual(archive.read_bytes(), payload)
            paths.append("PS2Recomp/ps2xRuntime/include/runtime/native_renderer.h")
            self.assertIsNone(selector.select(WINDOWS, Path(folder) / "unsupported.zip"))

    def test_native_refresh_pins_both_kits_and_rejects_unrelated_changes(self):
        native = selector.native
        for platform in (LINUX, WINDOWS):
            payload = package_bytes(platform, native.BASE_TAG)
            paths = [*native.HOST_SOURCES, "tools/desktop/compile_inputs.py"]
            with (self.subTest(platform=platform), tempfile.TemporaryDirectory() as folder,
                  patch.object(selector, "official_release", return_value=release(platform, payload, native.BASE_TAG)),
                  patch.object(selector, "git", return_value=native.BASE_COMMIT) as git,
                  patch.object(selector, "changed_inputs", return_value=paths),
                  patch("updates.urlopen", return_value=Download(payload)) as download):
                archive = Path(folder) / "kit"
                with self.assertRaisesRegex(ValueError, f"published {native.BASE_TAG}"):
                    selector.select(platform, archive)
                with (patch.dict(native.BASE_SHA256, {platform: hashlib.sha256(payload).hexdigest()}),
                      patch.dict(native.BASE_IDS, {platform: BUILD_ID})):
                    git.return_value = "0" * 40
                    with self.assertRaisesRegex(ValueError, f"published {native.BASE_TAG}"):
                        selector.select(platform, archive)
                    git.return_value = native.BASE_COMMIT
                    paths.append(selector.PIPELINE)
                    self.assertIsNone(selector.select(platform, archive))
                    paths.pop()
                    paths.append("PS2Recomp/ps2xIOP/src/emulator/unrelated.cpp")
                    self.assertIsNone(selector.select(platform, archive))
                    paths.pop()
                    missing = "game/overrides/sotc_free_roam.h"
                    paths.remove(missing)
                    self.assertIsNone(selector.select(platform, archive))
                    paths.append(missing)
                    download.assert_not_called()
                    result = selector.select(platform, archive)
                    self.assertEqual(result["COMPILER_REFRESH_NATIVE"], "true")
                    self.assertEqual(result["COMPILER_REFRESH_RUNTIME"], "true")
                    self.assertNotIn("COMPILER_REFRESH_RECIPE", result)

    def test_runtime_refresh_preserves_guest_inputs_and_invalidates_executable(self):
        native = selector.native
        for platform in (LINUX, WINDOWS):
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as folder:
                kit = Path(folder)
                library = kit / native.RUNTIME
                library.parent.mkdir()
                library.write_bytes(b"old runtime")
                updated = kit / "production.a"
                updated.write_bytes(b"new runtime")
                generator = kit / "bin" / ("ps2_recomp.exe" if platform == WINDOWS else "ps2_recomp")
                generator.parent.mkdir()
                generator.write_bytes(b"original generator")
                old = native.BASE_IDS[platform]
                manifest = dict(build_id=old, link_inputs=[native.RUNTIME], compatible_build_ids=[old],
                                guest_compile_inputs="verified", guest_generator=native.guest_generator_metadata(generator))
                metadata = kit / "manifest.json"
                metadata.write_text(json.dumps(manifest))
                with (patch.object(native, "production_runtime", return_value=updated),
                      patch.object(native, "changed_host_sources", return_value=native.SOURCES),
                      patch.object(native, "raw_guest_compile_inputs", return_value="wrong") as raw,
                      patch.object(native, "guest_compile_inputs", return_value="changed") as guest):
                    with self.assertRaisesRegex(ValueError, "Prior guest"):
                        native.refresh_runtime(kit, kit, platform)
                    raw.return_value = native.BASE_RAW_GUEST_INPUTS[platform]
                    with self.assertRaisesRegex(ValueError, "changed guest"):
                        native.refresh_runtime(kit, kit, platform)
                    self.assertEqual(library.read_bytes(), b"old runtime")
                    self.assertEqual(json.loads(metadata.read_bytes()), manifest)
                    guest.return_value = "verified"
                    native.refresh_runtime(kit, kit, platform)
                refreshed = json.loads(metadata.read_bytes())
                self.assertNotEqual(refreshed["build_id"], old)
                self.assertNotIn("compatible_build_ids", refreshed)
                self.assertEqual(refreshed["guest_compile_inputs"], "verified")
                self.assertEqual(library.read_bytes(), b"new runtime")
                self.assertEqual(generator.read_bytes(), b"original generator")

    def test_refresh_replaces_only_changed_host_artifacts(self):
        native = selector.native
        for platform in (LINUX, WINDOWS):
            cases = ((False, True, False, False), (True, False, False, True), (True, True, False, False),
                     (False, False, True, False), (True, True, True, True))
            for refresh_textures, refresh_iop, summoning, refresh_input in cases:
                refresh_base = refresh_textures or summoning
                with self.subTest(platform=platform, base=refresh_base, iop=refresh_iop,
                                  summoning=summoning, input=refresh_input), \
                        tempfile.TemporaryDirectory() as folder:
                    kit = Path(folder) / "kit"
                    build = Path(folder) / "build"
                    base = native.BASE_LIBRARIES[platform]
                    archives = [base, native.RUNTIME, native.IOP]
                    (kit / "lib").mkdir(parents=True)
                    for archive in archives:
                        (kit / archive).write_bytes(b"old archive")
                    generator = kit / "bin" / ("ps2_recomp.exe" if platform == WINDOWS else "ps2_recomp")
                    generator.parent.mkdir()
                    generator.write_bytes(b"original generator")
                    (build / "desktop-windows").mkdir(parents=True)
                    (build / "ps2xIOP").mkdir()
                    input_tool = "sotc-input-tool.exe" if platform == WINDOWS else "sotc-input-tool"
                    (kit / "bin" / input_tool).write_bytes(b"old input tool")
                    if refresh_input and platform == WINDOWS:
                        (build / "desktop-windows" / input_tool).write_bytes(b"current input tool")
                    runtime = build / "runtime.a"
                    runtime.write_bytes(b"current runtime")
                    if refresh_base:
                        (build / "desktop-windows" / Path(base).name).write_bytes(b"current base")
                    if refresh_iop:
                        (build / "ps2xIOP" / Path(native.IOP).name).write_bytes(b"current iop")
                    manifest = dict(build_id=native.BASE_IDS[platform], link_inputs=archives,
                                    compatible_build_ids=["a" * 24], guest_compile_inputs="verified",
                                    guest_generator=native.guest_generator_metadata(generator))
                    metadata = kit / "manifest.json"
                    metadata.write_text(json.dumps(manifest))
                    changed = set(native.SOURCES)
                    if refresh_textures:
                        changed.add("game/overrides/sotc_texture_mods.h")
                    if refresh_iop:
                        changed.update(native.IOP_SOURCES)
                    if summoning:
                        changed.update(native.SUMMONING_SOURCES)

                    if refresh_input:
                        changed.update(native.INPUT_SOURCES)

                    def linux_input(root, build, output):
                        self.assertEqual(root, native.ROOT)
                        output.write_bytes(b"current input tool")

                    def linux_build(root, build, output):
                        self.assertEqual(root, native.ROOT)
                        output.write_bytes(b"current base")

                    with (patch.object(native, "production_runtime", return_value=runtime),
                          patch.object(native, "changed_host_sources", return_value=changed),
                          patch.object(native, "build_base", side_effect=linux_build) as build_base,
                          patch.object(native, "verify_summoning_base") as verify_base,
                          patch.object(native, "build_input_tool", side_effect=linux_input) as build_input_tool,
                          patch.object(native, "raw_guest_compile_inputs",
                                       return_value=native.BASE_RAW_GUEST_INPUTS[platform]),
                          patch.object(native, "guest_compile_inputs", return_value="changed") as guest):
                        with self.assertRaisesRegex(ValueError, "changed guest"):
                            native.refresh_runtime(kit, build, platform)
                        for archive in archives:
                            self.assertEqual((kit / archive).read_bytes(), b"old archive")
                        self.assertEqual(json.loads(metadata.read_bytes()), manifest)
                        for source in changed - native.SOURCES:
                            self.assertFalse((kit / "source" / source).exists())
                        self.assertEqual((kit / "bin" / input_tool).read_bytes(), b"old input tool")
                        guest.return_value = "verified"
                        native.refresh_runtime(kit, build, platform)

                    self.assertEqual(build_base.call_count, 2 if refresh_base and platform == LINUX else 0)
                    self.assertEqual(verify_base.call_count, 2 if summoning else 0)
                    self.assertEqual(build_input_tool.call_count, 2 if refresh_input and platform == LINUX else 0)
                    self.assertEqual((kit / "bin" / input_tool).read_bytes(),
                                     b"current input tool" if refresh_input else b"old input tool")
                    refreshed = json.loads(metadata.read_bytes())
                    self.assertNotEqual(refreshed["build_id"], manifest["build_id"])
                    self.assertNotIn("compatible_build_ids", refreshed)
                    if summoning:
                        self.assertEqual(refreshed["colossus_summoning"], native.COLOSSUS_SUMMONING_PROTOCOL)
                    else:
                        self.assertNotIn("colossus_summoning", refreshed)
                    for field in ("link_inputs", "guest_compile_inputs", "guest_generator"):
                        self.assertEqual(refreshed[field], manifest[field])
                    self.assertEqual((kit / base).read_bytes(), b"current base" if refresh_base else b"old archive")
                    self.assertEqual((kit / native.RUNTIME).read_bytes(), b"current runtime")
                    self.assertEqual((kit / native.IOP).read_bytes(), b"current iop" if refresh_iop else b"old archive")
                    for source in changed - native.SOURCES:
                        data = (kit / "source" / source).read_bytes()
                        self.assertEqual(data, (native.ROOT / source).read_bytes())

    def test_invocation_base_requires_the_native_override_protocol(self):
        native = selector.native
        with tempfile.TemporaryDirectory() as folder, patch.object(native.subprocess, "check_output") as symbols:
            archive = Path(folder) / "libbase.a"
            archive.write_bytes(b"ordinary override")
            symbols.return_value = b"ordinary override"
            with self.assertRaisesRegex(ValueError, "missing the Invocation protocol"):
                native.verify_summoning_base(archive)
            symbols.return_value = b"00000000 W sotc_free_roam::selectBoss(unsigned char*, R5900Context*, PS2Runtime*)"
            with self.assertRaisesRegex(ValueError, "missing the Invocation protocol"):
                native.verify_summoning_base(archive)
            archive.write_bytes(b"ordinary override [free roam] session ready\n")
            native.verify_summoning_base(archive)

    def test_host_source_detection_ignores_checkout_line_endings(self):
        native = selector.native
        with tempfile.TemporaryDirectory() as folder:
            root, kit = (Path(folder) / name for name in ("checkout", "kit"))
            texture_header = "game/overrides/sotc_texture_mods.h"
            mixer = "PS2Recomp/ps2xIOP/src/native/sound_mixer.cpp"
            for relative in native.SOURCES | {mixer, texture_header}:
                current = root / relative
                current.parent.mkdir(parents=True, exist_ok=True)
                current.write_bytes(b"current source\r\n")
                prior = kit / "source" / relative
                prior.parent.mkdir(parents=True, exist_ok=True)
                prior.write_bytes(b"current source\n" if relative == texture_header else b"prior source\n")
            with patch.object(native, "ROOT", root):
                self.assertEqual(native.changed_host_sources(kit), native.SOURCES | {mixer})

    def test_linux_production_archive_requires_matching_ffmpeg_and_raylib(self):
        native = selector.native
        with tempfile.TemporaryDirectory() as folder:
            kit = Path(folder)
            target = kit / "ps2xRuntime"
            raylib = kit / "source/raylib"
            raylib.mkdir(parents=True)
            for header in ("raylib.h", "raymath.h", "rlgl.h"):
                (raylib / header).write_text("v1")
            lines = ["CMAKE_BUILD_TYPE:STRING=Release", "PS2X_ENABLE_VULKAN:BOOL=ON",
                     "PS2X_ENABLE_FFMPEG:BOOL=ON", "PS2X_ENABLE_IOP_RPC_TRACE:BOOL=OFF",
                     "PS2X_ENABLE_DEBUG_UI:BOOL=OFF", "PS2X_ENABLE_AGRESSIVE_LOGS:BOOL=OFF",
                     "CMAKE_CXX_FLAGS:STRING=-msse4.1", f"raylib_SOURCE_DIR:STATIC={raylib}",
                     f"PS2Runtime_BINARY_DIR:STATIC={target}",
                     f"PS2Runtime_SOURCE_DIR:STATIC={native.ROOT / 'PS2Recomp/ps2xRuntime'}"]
            (kit / "lib").mkdir()
            for lib in ("avcodec", "avformat", "avutil", "swresample", "swscale"):
                lines.append(f"FFMPEG_lib{lib}_VERSION:INTERNAL=60.1.2")
                (kit / "lib" / f"lib{lib}.so.60").touch()
            cache = kit / "CMakeCache.txt"
            cache.write_text("\n".join(lines))
            self.assertEqual(native.production_runtime(kit, kit, LINUX, None), target.resolve() / "libps2_runtime.a")
            (kit / "lib/libavcodec.so.60").unlink()
            with self.assertRaisesRegex(ValueError, "FFmpeg ABI"):
                native.production_runtime(kit, kit, LINUX, None)
            cache.write_text("\n".join(lines + [f"raylib_SOURCE_DIR:STATIC={kit}"]))
            (kit / "raylib.h").write_text("v2")
            with self.assertRaisesRegex(ValueError, "raylib header"):
                native.production_runtime(kit, kit, LINUX, None)

    def test_windows_production_archive_accepts_cmake_ucrt64_driver_alias(self):
        native = selector.native
        with tempfile.TemporaryDirectory() as folder:
            kit = Path(folder)
            target = kit / "ps2xRuntime"
            raylib = kit / "source/raylib"
            raylib.mkdir(parents=True)
            for header in ("raylib.h", "raymath.h", "rlgl.h"):
                (raylib / header).touch()
            prefix = kit / "ucrt64"
            driver = (prefix / "bin/c++.exe").resolve()
            archived_driver = kit / "toolchain/bin/g++.exe"
            archived_driver.parent.mkdir(parents=True)
            lines = ["CMAKE_BUILD_TYPE:STRING=Release", "PS2X_ENABLE_VULKAN:BOOL=ON",
                     "PS2X_ENABLE_FFMPEG:BOOL=ON", "PS2X_ENABLE_IOP_RPC_TRACE:BOOL=OFF",
                     "PS2X_ENABLE_DEBUG_UI:BOOL=OFF", "PS2X_ENABLE_AGRESSIVE_LOGS:BOOL=OFF",
                     "CMAKE_CXX_FLAGS:STRING=-msse4.1", f"raylib_SOURCE_DIR:STATIC={raylib}",
                     f"PS2Runtime_BINARY_DIR:STATIC={target}",
                     f"PS2Runtime_SOURCE_DIR:STATIC={native.ROOT / 'PS2Recomp/ps2xRuntime'}"]
            for lib in ("avcodec", "avformat", "avutil", "swresample", "swscale"):
                lines.append(f"FFMPEG_lib{lib}_VERSION:INTERNAL=60.1.2")
                (archived_driver.parent / f"lib{lib}-60.dll").touch()
            cache = kit / "CMakeCache.txt"
            cache.write_text("\n".join(lines + [f"CMAKE_CXX_COMPILER:FILEPATH={driver}"]))
            with patch.object(native.subprocess, "check_output") as check_output:
                check_output.side_effect = [b"c++.exe (MSYS2 16.2.0-1) 16.2.0\n", b"g++.exe (MSYS2 16.2.0-1) 16.2.0\n"]
                self.assertEqual(native.production_runtime(kit, kit, WINDOWS, prefix), target.resolve() / "libps2_runtime.a")
                self.assertEqual([args[0] for args, _ in check_output.call_args_list],
                                 [[str(driver), "--version"], [str(archived_driver), "--version"]])
                check_output.side_effect = [b"c++.exe (MSYS2 16.2.0-2) 16.2.0\n", b"g++.exe (MSYS2 16.2.0-1) 16.2.0\n"]
                with self.assertRaisesRegex(ValueError, "MSYS2 revision mismatch"):
                    native.production_runtime(kit, kit, WINDOWS, prefix)
            cache.write_text("\n".join(lines + [f"CMAKE_CXX_COMPILER:FILEPATH={kit / 'bin/c++.exe'}"]))
            with self.assertRaisesRegex(ValueError, "Expected the configured UCRT64 compiler"):
                native.production_runtime(kit, kit, WINDOWS, prefix)

    def test_dispatch_requires_all_inputs_and_verifies_digest_and_build_id(self):
        payload = package_bytes(WINDOWS)
        with (tempfile.TemporaryDirectory() as folder,
              patch.object(selector, "official_release", return_value=release(WINDOWS, payload)) as get_release,
              patch.object(selector, "git"), patch.object(selector, "changed_inputs", return_value=[]),
              patch("updates.urlopen", return_value=Download(payload))):
            archive = Path(folder) / "previous-package"
            self.assertIsNone(selector.select(WINDOWS, archive, force_build=True))
            with self.assertRaisesRegex(ValueError, "all three"):
                selector.select(WINDOWS, archive, tag=TAG)
            get_release.assert_not_called()
            with self.assertRaisesRegex(ValueError, "official package digest"):
                selector.select(WINDOWS, archive, tag=TAG, digest="0" * 64, build_id=BUILD_ID)
            with self.assertRaisesRegex(ValueError, "verified package manifest"):
                selector.select(WINDOWS, archive, tag=TAG, digest=hashlib.sha256(payload).hexdigest(),
                                build_id="0" * 24)
            get_release.assert_called_with(TAG)
            self.assertFalse(archive.exists())

    def test_platform_specific_changes_and_unknown_inputs(self):
        changes = "tools/desktop/main.py\0tools/linux/prepare_compiler.py\0tools/windows/package.py\0new/tool.cpp\0"
        with patch.object(selector, "git", return_value=changes):
            self.assertEqual(selector.changed_inputs("stable", LINUX), ["tools/linux/prepare_compiler.py", "new/tool.cpp"])
            self.assertEqual(selector.changed_inputs("stable", WINDOWS), ["tools/windows/package.py", "new/tool.cpp"])

    def test_refresh_checkout_rejects_uncommitted_compiler_inputs(self):
        native = selector.native
        approved = "\0".join([*native.HOST_SOURCES, "tools/qa/summoning/arena/native_floor.h"])
        with patch.object(selector, "git", side_effect=[approved, "tools/qa/summoning/probe.py\0"]):
            selector.validate_native_checkout(LINUX, None)
        for unrelated in ("tools/qa/summoning_support/build.cpp", "game/overrides/other.h"):
            with (patch.object(selector, "git", side_effect=[approved, unrelated + "\0"]),
                  self.assertRaisesRegex(ValueError, f"outside the {native.BASE_TAG} refresh")):
                selector.validate_native_checkout(LINUX, None)

    def test_windows_working_tree_ignores_crlf_from_a_different_git(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            fixtures = {
                "LICENSE": (b"same content\n", b"same content\r\n"),
                "tool.cpp": (b"before\n", b"after\r\n"),
                "data.bin": (b"\x00same\n", b"\x00same\r\n"),
            }
            subprocess.run(["git", "init", "--quiet"], cwd=root, check=True)
            subprocess.run(["git", "config", "--local", "core.autocrlf", "false"], cwd=root, check=True)
            for name, (original, _) in fixtures.items():
                (root / name).write_bytes(original)
            subprocess.run(["git", "add", "-f", "--", *fixtures], cwd=root, check=True)
            subprocess.run(["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.test",
                            "commit", "--quiet", "-m", "baseline"], cwd=root, check=True)
            for name, (_, updated) in fixtures.items():
                (root / name).write_bytes(updated)
            with patch.object(selector.native, "ROOT", root):
                self.assertEqual(selector.changed_inputs("HEAD", WINDOWS, working_tree=True),
                                 ["data.bin", "tool.cpp"])
                self.assertEqual(selector.changed_inputs("HEAD", LINUX, working_tree=True),
                                 ["LICENSE", "data.bin", "tool.cpp"])

    def test_git_free_checkout_checks_the_prior_corresponding_source(self):
        native = selector.native
        with tempfile.TemporaryDirectory() as folder:
            root, prior = (Path(folder) / name for name in ("export", "prior"))
            for relative in native.SOURCES | native.IOP_SOURCES | native.SUMMONING_SOURCES | {
                "tools/qa/summoning/probe.py"
            }:
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"current source")
            pipeline_path = "tools/desktop/pipeline.py"
            for checkout, data in ((root, b"same line\r\n"), (prior, b"same line\n")):
                path = checkout / pipeline_path
                path.parent.mkdir(parents=True)
                path.write_bytes(data)
            for platform in (LINUX, WINDOWS):
                with self.subTest(platform=platform), patch.object(native, "ROOT", root):
                    selector.validate_native_checkout(platform, prior)
                    (prior / pipeline_path).write_bytes(b"unrelated change\n")
                    with self.assertRaisesRegex(ValueError, pipeline_path):
                        selector.validate_native_checkout(platform, prior)
                    (prior / pipeline_path).write_bytes(b"same line\n")

    def test_windows_configuration_changes_invalidate_reuse(self):
        workflow = (Path(__file__).resolve().parents[2] / selector.WINDOWS_WORKFLOW).read_text()
        changes = selector.WINDOWS_WORKFLOW + "\0"
        modified = workflow.replace("-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_TEST=ON")
        with patch.object(selector, "git", side_effect=[changes, workflow, modified]):
            self.assertEqual(selector.changed_inputs("stable", WINDOWS), [selector.WINDOWS_WORKFLOW])
        with patch.object(selector, "git", side_effect=[changes, workflow, workflow]):
            self.assertEqual(selector.changed_inputs("stable", WINDOWS), [])
