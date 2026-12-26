"""Exercise preparation, memory limits and cache selection without a disc or compiler."""
import concurrent.futures
from contextlib import nullcontext
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/desktop"))
from compile_inputs import MEMORY_CARD_SOURCE, guest_compile_inputs, raw_guest_compile_inputs
from pal_vu1 import UnsupportedManager, hash_image, recipes, verified_images
from pipeline import (GENERATED_HEADER_PREFIX_BYTES, MIB, PAL_BOOT, PAL_VU1_AOT_MODE,
                      WINDOWS_CORE_RECORD, Pipeline, PrecompiledHeader,
                      build_workers, cgroup_memory_headroom, count_windows_cores, executable_name, managed_directory)


class PreparePipelineTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        available = root / "program/compiler"
        available.mkdir(parents=True)
        (available / "manifest.json").write_text(json.dumps({"build_id": "fixture", "link_inputs": ["lib/fixture.a"]}))
        self.pipeline = Pipeline(root / "program", root / "data",
                                 {"SOTC_BUILD_JOBS": "1", "SOTC_BUILD_BATCH_SIZE": "1"})
        self.header = PrecompiledHeader(root)
        self.commands = []
        self.link_command = None
        self.fail_on_pch = False
        self.pipeline.run = self.run_fixture

    def run_fixture(self, args, cwd=None, env=None):
        if "-c" in args or "c++-header" in args:
            self.commands.append(args)
            if self.fail_on_pch and ("-include" in args or "-include-pch" in args):
                raise subprocess.CalledProcessError(1, args)
            Path(args[-1]).touch()
        else:
            self.link_command = args

    def stage(self, name):
        directory = self.pipeline.work / name
        generated = directory / "output"
        generated.mkdir(parents=True)
        (generated / "a.cpp").write_bytes(GENERATED_HEADER_PREFIX_BYTES.replace(b"\n", b"\r\n"))
        (generated / "b.cpp").write_text("// special source with a different header order\n")
        return directory

    def test_only_matching_uncached_batches_share_the_header(self):
        boot = self.stage("boot")
        kernel = self.stage("kernel")
        self.pipeline.compile(boot)
        self.commands.clear()
        self.pipeline.compile(boot, precompiled=self.header)
        self.assertEqual(self.commands, [])
        self.assertIsNone(self.header.ready)

        self.pipeline.compile(kernel, precompiled=self.header)
        (boot / "objects/batch-0000.key").unlink()
        self.pipeline.compile(boot, precompiled=self.header)
        self.assertEqual(sum("c++-header" in command for command in self.commands), 1)
        self.assertEqual(["-include" in command for command in self.commands if "-c" in command],
                         [True, False, True])

    def test_failure_retries_without_header_and_keeps_result(self):
        boot = self.stage("boot")
        self.fail_on_pch = True
        self.pipeline.compile(boot, precompiled=self.header)
        self.assertEqual(["-include" in command for command in self.commands if "-c" in command],
                         [True, False, False])
        self.assertFalse(self.header.ready)
        self.assertTrue((boot / "objects/batch-0000.key").is_file())
        self.assertIn("precompiled-header-fallback", self.pipeline.log.read_text(encoding="utf-8"))

    def test_legacy_kit_and_compiler_overrides_bypass_shared_cache(self):
        with patch("pipeline.guest_compile_inputs") as digest:
            self.assertIsNone(self.pipeline.shared_compile_inputs())
            self.pipeline.manifest["guest_compile_inputs"] = "0" * 64
            self.pipeline.env["CPATH"] = ""
            self.assertIsNone(self.pipeline.shared_compile_inputs())
            digest.assert_not_called()

    def test_pal_recipe_rejects_unknown_manager_and_checks_reconstructed_images(self):
        manager = self.pipeline.data / "MANAGER.XFF"
        manager.write_bytes(bytes(4))
        with self.assertRaises(UnsupportedManager):
            verified_images(manager)
        with patch("pal_vu1.MANAGER_SHA256", hashlib.sha256(manager.read_bytes()).hexdigest()):
            with self.assertRaisesRegex(ValueError, "Unexpected PAL MANAGER"):
                verified_images(manager)
            expected_hash = hash_image(bytes(0x4000))
            with patch("pal_vu1.recipes", [(expected_hash, [(0, 0, 4)], "0000")]):
                self.assertEqual(verified_images(manager), [(expected_hash, bytes(0x4000), "0000")])
            with patch("pal_vu1.recipes", [("0" * 16, [(0, 0, 4)], "0000")]):
                with self.assertRaisesRegex(ValueError, "does not match"):
                    verified_images(manager)

    @unittest.skipUnless(sys.platform == "linux", "PAL AOT is available in the Linux kit")
    def test_pal_aot_reuses_guest_batches_and_links_only_four_units(self):
        previous = self.pipeline
        pipeline = self.pipeline = Pipeline(previous.program, previous.data, previous.env, boot_name=PAL_BOOT)
        pipeline.manifest["pal_vu1_aot"] = 1
        pipeline.env["SOTC_BUILD_JOBS"] = "2"
        pipeline.env["SOTC_BUILD_PCH"] = "0"
        disc = pipeline.data / "disc:fixture"
        disc.mkdir()
        (disc / "MANAGER.XFF").write_bytes(b"unsupported fixture")
        pipeline.run = self.run_fixture
        folder = self.stage("gamecore")
        pipeline.compile(folder)
        game = folder / executable_name("game")
        game.write_bytes(b"interpreter")
        stamp = pipeline.work / "complete.json"
        stamp.write_text(json.dumps({"compiler": pipeline.compiler, "sha256": hashlib.sha256(b"interpreter").hexdigest()}))
        self.commands.clear()

        # Unknown discs keep using the previous interpreter cache.
        with patch.object(pipeline, "prepare_stages") as stages:
            self.assertEqual(pipeline.prepare(disc), game)
            stages.assert_not_called()

        images = [(name, bytes(0x4000), entries) for name, _, entries in recipes]
        generator = pipeline.work / "manager" / executable_name("game")
        workspaces = []
        vu1_workers = threading.Barrier(2)

        def run(args, cwd=None, env=None, *, timeout=None):
            if timeout is None:
                if "-c" in args and Path(args[-3]).name.startswith("vu1rec_"):
                    vu1_workers.wait(timeout=5)
                if "-c" not in args:
                    self.assertEqual(game.read_bytes(), b"interpreter")
                    Path(args[-1]).write_bytes(b"compiled VU1")
                self.run_fixture(args, cwd, env)
                return
            self.assertEqual(args, [generator, disc / PAL_BOOT])
            self.assertEqual(env["PS2X_VU1_GEN"], "images:sources")
            self.assertEqual(env["PS2X_VU1_GEN_KEEP_FLAGS"], "1")
            self.assertEqual(len(list((cwd / "images").iterdir())), 8)
            for name, _, _ in images:
                (cwd / "sources" / f"vu1rec_{name}.cpp").write_text("// fixture")
            (cwd / "sources/vu1fast_fixture.cpp").touch()
            workspaces.append(cwd)

        def stage(stage_folder, *, step, precompiled, vu1_objects=()):
            if step < 4:
                self.assertFalse(vu1_objects)
                return stage_folder / executable_name("game")
            self.assertEqual(stage_folder, folder)
            return pipeline.compile(folder, vu1_objects=vu1_objects)

        with (patch("pipeline.verified_images", return_value=images),
              patch.object(pipeline, "run", side_effect=run),
              patch.object(pipeline, "generate_boot") as generate_boot,
              patch.object(pipeline, "compile_generated"),
              patch.object(pipeline, "capture", return_value=pipeline.work / "capture.bin"),
              patch.object(pipeline, "helper"),
              patch.object(pipeline, "stage", side_effect=stage)):
            self.assertEqual(pipeline.prepare(disc), game)
            self.assertEqual(pipeline.prepare(disc), game)
            generate_boot.assert_called_once()
        self.assertEqual(json.loads(stamp.read_text())["pal_vu1_mode"], PAL_VU1_AOT_MODE)
        self.assertEqual(game.read_bytes(), b"compiled VU1")
        self.assertEqual(len(self.commands), 4)
        self.assertTrue(all("-O3" in args and "-DPS2X_VU1_TRUST_FPU=1" not in args for args in self.commands))
        linked_objects = [Path(arg).name for arg in self.link_command if str(arg).endswith(".o")]
        self.assertEqual(linked_objects, ["batch-0000.o", "batch-0001.o", *[f"vu1rec_{name}.o" for name, _, _ in images]])
        self.assertTrue(all(not workspace.exists() for workspace in workspaces))

    @unittest.skipUnless(sys.platform == "linux", "PAL AOT is available in the Linux kit")
    def test_pal_aot_failure_caches_the_interpreter_fallback(self):
        previous = self.pipeline
        pipeline = Pipeline(previous.program, previous.data, previous.env, boot_name=PAL_BOOT)
        pipeline.manifest["pal_vu1_aot"] = 1
        pipeline.env["SOTC_BUILD_PCH"] = "0"
        disc = pipeline.data / "disc"
        images = [(name, bytes(0x4000), entries) for name, _, entries in recipes]
        final = pipeline.work / "gamecore" / executable_name("game")
        workspaces = []

        def run(args, cwd=None, env=None, *, timeout=None):
            if timeout is None:
                raise subprocess.CalledProcessError(1, args)
            workspaces.append(cwd)
            for name, _, _ in images:
                (cwd / "sources" / f"vu1rec_{name}.cpp").write_text("// fixture")

        def stage(folder, *, step, precompiled, vu1_objects=()):
            self.assertFalse(vu1_objects)
            game = folder / executable_name("game")
            game.write_bytes(b"interpreter")
            return game

        with (patch("pipeline.verified_images", return_value=images),
              patch.object(pipeline, "run", side_effect=run),
              patch.object(pipeline, "generate_boot") as generate_boot,
              patch.object(pipeline, "compile_generated"),
              patch.object(pipeline, "capture", return_value=pipeline.work / "capture.bin"),
              patch.object(pipeline, "helper"),
              patch.object(pipeline, "stage", side_effect=stage)):
            self.assertEqual(pipeline.prepare(disc), final)
            self.assertEqual(pipeline.prepare(disc), final)
            generate_boot.assert_called_once()
        stamp = json.loads((pipeline.work / "complete.json").read_text())
        self.assertEqual(stamp["pal_vu1_mode"], "interpreter")
        self.assertEqual(stamp["pal_vu1_requested_mode"], PAL_VU1_AOT_MODE)
        self.assertIn("pal-vu1-fallback mode=interpreter", pipeline.log.read_text(encoding="utf-8"))
        self.assertTrue(all(not workspace.exists() for workspace in workspaces))

    def test_mpeg_cache_compatibility_requires_the_complete_kit(self):
        bundle = self.pipeline.bundle
        stubs = bundle / "source/PS2Recomp/ps2xRuntime/src/lib/Kernel/Stubs"
        stubs.mkdir(parents=True)
        driver = bundle / "toolchain/bin/clang++"
        driver.parent.mkdir(parents=True)
        files = [stubs / name for name in ("CD.cpp", "MPEG.cpp", "MPEG.h", "CD.h")] + [driver]
        for path in files:
            path.write_bytes(b"original")
        original = raw_guest_compile_inputs(bundle)
        for path in files[:3]:
            path.write_bytes(b"mpeg fix")
        patched = raw_guest_compile_inputs(bundle)
        self.assertNotEqual(original, patched)
        self.assert_only_the_known_kit_is_compatible("MPEG", bundle, files, original, patched)

    def test_toolchain_cache_compatibility_requires_the_complete_kit(self):
        bundle = self.pipeline.bundle
        header = bundle / "source/PS2Recomp/ps2xRuntime/include/guest.h"
        files = [bundle / "toolchain/bin" / name for name in ("libstdc++-6.dll", "clang++.exe")] + [header]
        for path in files:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"original")
        original = raw_guest_compile_inputs(bundle)
        files[0].write_bytes(b"rebuilt")
        patched = raw_guest_compile_inputs(bundle)
        self.assertNotEqual(original, patched)
        self.assert_only_the_known_kit_is_compatible("TOOLCHAIN", bundle, files, original, patched)

    def assert_only_the_known_kit_is_compatible(self, name, bundle, files, original, patched):
        with patch.dict(f"compile_inputs.{name}_OBJECT_COMPATIBILITY", {patched: original}):
            self.assertEqual(guest_compile_inputs(bundle), original)
            for path in files:
                with self.subTest(path=path):
                    before = path.read_bytes()
                    path.write_bytes(before + b"!")
                    actual = raw_guest_compile_inputs(bundle)
                    self.assertNotIn(actual, (original, patched))
                    self.assertEqual(guest_compile_inputs(bundle), actual)
                    path.write_bytes(before)

    def test_card_restore_cache_compatibility_is_scoped_to_the_known_host_file(self):
        bundle = self.pipeline.bundle
        source = bundle / "source" / MEMORY_CARD_SOURCE
        source.parent.mkdir(parents=True)
        header = source.with_suffix(".h")
        header.write_bytes(b"original guest header")
        original, patched = b"original host implementation", b"restored card detection"
        source.write_bytes(original)
        baseline = raw_guest_compile_inputs(bundle)
        source.write_bytes(patched)
        known = {hashlib.sha256(patched).hexdigest(): hashlib.sha256(original).hexdigest()}
        with patch.dict("compile_inputs.MEMORY_CARD_OBJECT_COMPATIBILITY", known):
            self.assertNotEqual(raw_guest_compile_inputs(bundle), baseline)
            self.assertEqual(guest_compile_inputs(bundle), baseline)
            source.write_bytes(patched + b"!")
            self.assertEqual(guest_compile_inputs(bundle), raw_guest_compile_inputs(bundle))
            source.write_bytes(patched)
            header.write_bytes(b"changed guest header")
            self.assertNotEqual(guest_compile_inputs(bundle), baseline)

    def test_scheduler_cache_compatibility_is_scoped_to_the_known_host_files(self):
        bundle = self.pipeline.bundle
        relative = "PS2Recomp/ps2xRuntime/include/runtime/ee_scheduler.h"
        source = bundle / "source" / relative
        source.parent.mkdir(parents=True, exist_ok=True)
        neighbor = source.with_name("guest.h")
        original, patched = b"original scheduler", b"patched scheduler"
        neighbor.write_bytes(patched)
        source.write_bytes(original)
        baseline = raw_guest_compile_inputs(bundle)
        source.write_bytes(patched)
        known = {relative: {hashlib.sha256(patched).hexdigest(): hashlib.sha256(original).hexdigest()}}
        with patch.dict("compile_inputs.SCHEDULER_OBJECT_COMPATIBILITY", known):
            self.assertNotEqual(raw_guest_compile_inputs(bundle), baseline)
            self.assertEqual(guest_compile_inputs(bundle), baseline)
            source.write_bytes(patched + b"!")
            self.assertEqual(guest_compile_inputs(bundle), raw_guest_compile_inputs(bundle))
            source.write_bytes(patched)
            neighbor.write_bytes(original)
            self.assertNotEqual(guest_compile_inputs(bundle), baseline)

    def test_redirected_sdk_header_directory_disables_shared_cache(self):
        pipeline = self.pipeline
        include = pipeline.bundle / "toolchain/include"
        include.mkdir(parents=True)
        headers = include / "nested"
        headers.mkdir()
        header = headers / "value.h"
        header.write_text("#define VALUE 1\n")
        declared = guest_compile_inputs(pipeline.bundle)
        pipeline.manifest["guest_compile_inputs"] = declared
        self.assertEqual(pipeline.shared_compile_inputs(), declared)

        external = headers.rename(include.parent / "external")
        if sys.platform == "win32":
            # Directory junctions exercise the reparse-point guard without
            # requiring the Windows privilege for creating symbolic links.
            import _winapi
            _winapi.CreateJunction(str(external), str(headers))
        else:
            headers.symlink_to(external, target_is_directory=True)
        header.write_text("#define VALUE 2\n")
        self.assertIsNone(pipeline.shared_compile_inputs())

    def check_boot_verification(self, *, readable):
        pipeline = self.pipeline
        declared, actual = "a" * 64, "b" * 64
        pipeline.manifest["guest_compile_inputs"] = declared
        pipeline.env["SOTC_BUILD_PCH"] = "0"
        config = pipeline.source / "game/scus.toml"
        config.parent.mkdir(parents=True)
        config.write_text('input = "fixture"\n')
        self.stage("boot")  # Previous output must be removed before generation.
        checking, generated, finished = threading.Event(), threading.Event(), threading.Event()
        stages = []

        def verify(bundle):
            checking.set()
            self.assertTrue(generated.wait(3), "verification should overlap boot generation")
            finished.set()
            if not readable:
                raise OSError("unreadable SDK file")
            return actual

        def generate(args, cwd=None, env=None):
            output = cwd / "output"
            output.mkdir()
            (output / "guest.cpp").write_bytes(b"// fixture\n")
            if cwd.name == "boot":
                self.assertTrue(checking.wait(3))
                self.assertFalse((pipeline.data / "guest-objects-v1").exists())
                generated.set()

        def compile_output(folder, *, step, precompiled, capture, compile_directory=None, compile_inputs=None):
            self.assertTrue(finished.is_set())
            self.assertEqual(compile_inputs, actual if readable else None)
            self.assertEqual(compile_directory is not None, readable)
            self.assertTrue(((compile_directory or folder) / "output/guest.cpp").is_file())
            stages.append(folder.name)
            game = folder / executable_name("game")
            game.write_bytes(b"fixture")
            return game

        with (patch("pipeline.guest_compile_inputs", side_effect=verify) as digest,
              patch.object(pipeline, "helper"), patch.object(pipeline, "run", side_effect=generate) as generator,
              patch.object(pipeline, "compile", side_effect=compile_output),
              patch.object(pipeline, "capture", return_value=pipeline.work / "capture.bin")):
            self.assertTrue(pipeline.prepare(pipeline.data / "disc").is_file())
            digest.assert_called_once_with(pipeline.bundle)
            self.assertEqual(generator.call_count, 4)
        self.assertEqual(stages, ["boot", "kernel", "manager", "gamecore"])
        self.assertEqual((pipeline.data / "guest-objects-v1").exists(), readable)

    def test_boot_generation_overlaps_verification_and_cache_uses_actual_digest(self):
        self.check_boot_verification(readable=True)

    def test_unreadable_sdk_compiles_fresh_boot_locally_without_regeneration(self):
        self.check_boot_verification(readable=False)

    def test_failed_boot_joins_verification_worker(self):
        pipeline = self.pipeline
        pipeline.manifest["guest_compile_inputs"] = "a" * 64
        checking, release = threading.Event(), threading.Event()
        worker = []

        def verify(bundle):
            worker.append(threading.current_thread())
            checking.set()
            self.assertTrue(release.wait(3))
            return "b" * 64

        def broken_boot(*args, **kwargs):
            self.assertTrue(checking.wait(3))
            release.set()
            raise RuntimeError("boot failed")

        with (patch("pipeline.guest_compile_inputs", side_effect=verify),
              patch.object(pipeline, "generate_boot", side_effect=broken_boot),
              patch.object(pipeline, "prepare_stages") as stages):
            with self.assertRaisesRegex(RuntimeError, "boot failed"):
                pipeline.prepare(pipeline.data / "disc")
            stages.assert_not_called()
        self.assertFalse(worker[0].is_alive())
        self.assertFalse((pipeline.work / "complete.json").exists())

    def test_verifier_log_waits_for_boot_stdout_and_preserves_hash_duration_on_failure(self):
        pipeline = self.pipeline
        pipeline.manifest["guest_compile_inputs"] = "a" * 64
        child_open, worker_done = threading.Event(), threading.Event()
        verify = pipeline.shared_compile_inputs
        now = [0.0]

        def digest(bundle):
            self.assertTrue(child_open.wait(3))
            now[0] = 2.0
            return "b" * 64

        def worker(**kwargs):
            result = verify(**kwargs)
            worker_done.set()
            return result

        def broken_boot(*args, **kwargs):
            with pipeline.log.open("a", encoding="utf-8") as stdout:
                stdout.write("child-before\n")
                stdout.flush()
                child_open.set()
                self.assertTrue(worker_done.wait(3))
                self.assertNotIn("compile-inputs", pipeline.log.read_text(encoding="utf-8"))
                now[0] = 20.0
                stdout.write("child-after\n")
            raise RuntimeError("boot failed")

        with (patch("pipeline.time.monotonic", side_effect=lambda: now[0]),
              patch("pipeline.guest_compile_inputs", side_effect=digest),
              patch.object(pipeline, "shared_compile_inputs", side_effect=worker),
              patch.object(pipeline, "generate_boot", side_effect=broken_boot)):
            with self.assertRaisesRegex(RuntimeError, "boot failed"):
                pipeline.prepare(pipeline.data / "disc")
        self.assertEqual(pipeline.log.read_text(encoding="utf-8").splitlines()[-3:],
                         ["child-before", "child-after",
                          f"[prepare] compile-inputs matches_package=False fingerprint={'b' * 64} elapsed=2.00s"])

    def test_unexpected_verification_error_aborts_before_compilation(self):
        pipeline = self.pipeline
        pipeline.manifest["guest_compile_inputs"] = "a" * 64
        with (patch("pipeline.guest_compile_inputs", side_effect=RuntimeError("unexpected error")),
              patch.object(pipeline, "generate_boot"), patch.object(pipeline, "prepare_stages") as stages):
            with self.assertRaisesRegex(RuntimeError, "unexpected error"):
                pipeline.prepare(pipeline.data / "disc")
            stages.assert_not_called()
        self.assertFalse((pipeline.data / "guest-objects-v1").exists())

    def test_larger_batches_start_first_with_original_sources_and_link_order(self):
        folder = self.stage("boot")
        names = ["a", "b", "c", "d", "e", "f", "g", "h"]
        for name, size in zip(names, (1, 1, 2, 8, 7, 7, 9, 1)):
            (folder / "output" / (name + ".cpp")).write_bytes(b" " * size)
        self.pipeline.env["SOTC_BUILD_BATCH_SIZE"] = "2"
        submitted = []
        submit = concurrent.futures.ThreadPoolExecutor.submit
        now = 0

        def record(pool, function, item):
            index, files = item
            submitted.append((index, [source.stem for source in files]))
            return submit(pool, function, item)

        def completed(futures):
            nonlocal now
            for future in futures:
                now += 4
                yield future

        with (patch("pipeline.build_workers", return_value=2),
              patch.object(concurrent.futures.ThreadPoolExecutor, "submit", record),
              patch("pipeline.concurrent.futures.as_completed", side_effect=completed),
              patch("pipeline.time.monotonic", side_effect=lambda: now),
              patch("pipeline.remaining_time", return_value="6 s") as estimate):
            self.pipeline.compile(folder)
        self.assertEqual(submitted, [(2, ["e", "f"]), (1, ["c", "d"]), (3, ["g", "h"]), (0, ["a", "b"])])
        self.assertAlmostEqual(estimate.call_args_list[0].args[0], 4 * (10 + 10 + 2) / 14)
        response = folder / "link.rsp"
        arguments = ([line.strip('"') for line in response.read_text().splitlines()] if response.is_file()
                     else [str(argument) for argument in self.link_command])
        self.assertEqual([Path(arg).name for arg in arguments if arg.endswith(".o")],
                         [f"batch-{index:04}.o" for index in range(4)])

    def test_shared_work_directory_rejects_redirected_parents(self):
        cache = self.pipeline.data / "guest-objects-v1"
        cache.mkdir()
        outside = self.pipeline.data.parent / "unmanaged"
        outside.mkdir()
        try:
            (cache / "scus").symlink_to(outside, target_is_directory=True)
        except (OSError, NotImplementedError) as error:
            self.skipTest(f"Creating symlinks is unavailable: {error}")
        with self.assertRaisesRegex(ValueError, "regular preparation directory"):
            managed_directory(self.pipeline.data, "guest-objects-v1", "scus", "clang")
        self.assertFalse((outside / "clang").exists())

    def test_clang_compiles_and_gcc_links(self):
        toolchain = self.pipeline.bundle / "toolchain"
        clang = toolchain / "bin" / executable_name("clang++")
        clang.parent.mkdir(parents=True)
        clang.touch()
        (toolchain / "include/c++/16/x86_64-w64-mingw32").mkdir(parents=True)
        self.pipeline = Pipeline(self.pipeline.program, self.pipeline.data, self.pipeline.env)
        self.pipeline.run = self.run_fixture
        final = self.stage("gamecore")
        self.pipeline.compile(final, precompiled=self.header)

        commands = [command for command in self.commands if "-c" in command]
        self.assertTrue(all(Path(command[0]) == clang for command in commands))
        self.assertIn("-include-pch", commands[0])
        self.assertIn("-O1", commands[0])
        self.assertNotIn("-include-pch", commands[1])
        self.assertEqual(Path(self.link_command[0]).name, executable_name("g++"))

    def test_linker_requires_packaged_windows_clang_and_matching_lld_bytes(self):
        pipeline = self.pipeline
        installed = pipeline.bundle / "toolchain/bin/ld.lld.exe"
        installed.parent.mkdir(parents=True)
        content = b"packaged linker fixture"
        metadata = {"driver": "clang-lld", "sha256": hashlib.sha256(content).hexdigest()}
        pipeline.manifest["guest_linker"] = metadata
        pipeline.use_clang = True
        with patch("pipeline.WINDOWS", True):
            self.assertEqual(pipeline.verified_guest_linker(), "gnu")
            installed.write_bytes(content)
            self.assertEqual(pipeline.verified_guest_linker(), "clang-lld")
            for name in ("CPATH", "library_path"):
                with patch.dict(pipeline.env, {name: ""}):
                    self.assertEqual(pipeline.verified_guest_linker(), "gnu")
            with patch.object(pipeline, "use_clang", False):
                self.assertEqual(pipeline.verified_guest_linker(), "gnu")
            for invalid in (None, {}, {**metadata, "driver": "unknown"}, {**metadata, "sha256": 123}):
                with patch.dict(pipeline.manifest, {"guest_linker": invalid}):
                    self.assertEqual(pipeline.verified_guest_linker(), "gnu")
            installed.write_bytes(b"replaced linker")
            self.assertEqual(pipeline.verified_guest_linker(), "gnu")
        installed.write_bytes(content)
        with patch("pipeline.WINDOWS", False):
            self.assertEqual(pipeline.verified_guest_linker(), "gnu")

    def test_verified_lld_links_with_pinned_driver_and_original_gnu_inputs(self):
        pipeline = self.pipeline
        tc = pipeline.bundle / "toolchain"
        (tc / "bin").mkdir(parents=True)
        (tc / "include/c++/16/x86_64-w64-mingw32").mkdir(parents=True)
        clang = tc / "bin/clang++.exe"
        clang.touch()
        lld = tc / "bin/ld.lld.exe"
        lld.write_bytes(b"linker fixture")
        pipeline.clang, pipeline.use_clang = clang, True
        pipeline.manifest["guest_linker"] = {"driver": "clang-lld", "sha256": hashlib.sha256(lld.read_bytes()).hexdigest()}
        pipeline.env["SOTC_BUILD_PCH"] = "0"
        boot = self.stage("boot")
        links = []

        def stages(*args):
            for name in ("kernel", "gamecore"):
                stage = self.stage(name)
                game = pipeline.compile(stage)
                links.append(self.link_command)
                game.write_bytes(b"linked")

        with (patch("pipeline.WINDOWS", True), patch("pipeline.build_workers", return_value=2),
              patch("pipeline.build_lock", return_value=nullcontext()),
              patch.object(pipeline, "generate_boot"), patch.object(pipeline, "prepare_stages", side_effect=stages),
              patch.object(pipeline, "verified_guest_linker", wraps=pipeline.verified_guest_linker) as verify):
            self.assertTrue(pipeline.prepare(pipeline.data / "disc").is_file())
            verify.assert_called_once()
            pipeline.compile(boot)
            self.assertEqual(verify.call_count, 2)
            actual = self.link_command
            response_bytes = (boot / "link.rsp").read_bytes()
            installed = "--ld-path=" + lld.absolute().as_posix()
            options = ["--no-default-config", "--target=x86_64-w64-windows-gnu", "-stdlib=libstdc++",
                       "--rtlib=libgcc", "--unwindlib=libgcc", "-fuse-ld=lld", installed, "-Wl,--threads=2"]
            for command in [*links, actual]:
                self.assertEqual(Path(command[0]), clang)
                for option in options:
                    self.assertIn(option, command)
            self.assertTrue(all("-fuse-ld=lld" not in command for command in self.commands))
            lld.write_bytes(b"modified")
            pipeline.compile(boot)
            self.assertEqual(Path(self.link_command[0]), tc / "bin/g++.exe")
            self.assertEqual([arg for arg in actual[1:] if arg not in options], self.link_command[1:])
            self.assertEqual((boot / "link.rsp").read_bytes(), response_bytes)
        log = pipeline.log.read_text(encoding="utf-8")
        self.assertIn("[prepare] link stage=boot linker=clang-lld ", log)
        self.assertIn("[prepare] link stage=boot linker=gnu ", log)

    def test_worker_budget_and_override(self):
        with patch("pipeline.os.process_cpu_count", return_value=8, create=True):
            with (patch("pipeline.available_memory", return_value=3072 * MIB),
                  patch("pipeline.cgroup_memory_headroom", return_value=None)):
                self.assertEqual(build_workers({}), 3)
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "6"}), 6)
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "bad"}), 3)
            with patch("pipeline.available_memory", return_value=1024 * MIB):
                self.assertEqual(build_workers({}), 1)
            with (patch("pipeline.WINDOWS", False),
                  patch("pipeline.cgroup_memory_headroom", return_value=2304 * MIB)):
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "6"}), 2)

    def test_windows_clang_auto_respects_physical_cores_and_legacy_floor(self):
        with (patch("pipeline.WINDOWS", True),
              patch("pipeline.os.process_cpu_count", return_value=12, create=True),
              patch("pipeline.windows_physical_cores", return_value=6) as cores,
              patch("pipeline.available_memory") as memory):
            for available_mib, expected in ((4096, 6), (5120, 6), (8192, 8), (1024, 1)):
                with self.subTest(available_mib=available_mib):
                    memory.return_value = available_mib * MIB
                    self.assertEqual(build_workers({}, clang=True), expected)
            memory.return_value = None
            cores.reset_mock()
            self.assertEqual(build_workers({}, clang=True), 2)
            cores.assert_not_called()

            memory.return_value = 4096 * MIB
            cores.return_value = None
            self.assertEqual(build_workers({}, clang=True), 4)

            # Preserve the existing logical-CPU headroom on machines without SMT.
            with patch("pipeline.os.process_cpu_count", return_value=4):
                cores.return_value = 4
                memory.return_value = 12288 * MIB
                self.assertEqual(build_workers({}, clang=True), 3)

    def test_clang_automatic_policy_preserves_manual_gcc_and_linux_results(self):
        with (patch("pipeline.os.process_cpu_count", return_value=12, create=True),
              patch("pipeline.available_memory", return_value=4096 * MIB),
              patch("pipeline.windows_physical_cores", return_value=6) as cores):
            with patch("pipeline.WINDOWS", True):
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "2"}, clang=True), 2)
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "32"}, clang=True), 8)
                self.assertEqual(build_workers({"SOTC_BUILD_JOBS": "bad"}, clang=True), 4)
                self.assertEqual(build_workers({}), 4)
            with patch("pipeline.WINDOWS", False):
                self.assertEqual(build_workers({}, clang=True), 4)
            cores.assert_not_called()

    def test_windows_clang_auto_counts_only_cores_allowed_by_affinity(self):
        record = WINDOWS_CORE_RECORD
        topology = b"".join(record.pack(0, record.size, 1, 3 << (2 * core), 1) for core in range(12))
        topology += record.pack(0, record.size, 1, 3, 0)
        process_mask = 0xff
        physical_cores = count_windows_cores(topology, 1, process_mask)
        self.assertEqual(physical_cores, 4)
        with (patch("pipeline.WINDOWS", True),
              patch("pipeline.os.process_cpu_count", return_value=8, create=True),
              patch("pipeline.available_memory", return_value=4096 * MIB),
              patch("pipeline.windows_physical_cores", return_value=physical_cores)):
            self.assertEqual(build_workers({}, clang=True), 4)

        bad_records = (topology[:-1], topology + topology[:record.size],
                       record.pack(0, record.size, 2, 3, 1), record.pack(0, 0, 1, 3, 1),
                       topology[record.size:])
        for invalid in bad_records:
            self.assertIsNone(count_windows_cores(invalid, 1, process_mask))

    def test_cgroup_limits_follow_mount_roots_and_process_ancestors(self):
        root = self.pipeline.data
        proc = root / "proc"
        proc.mkdir()
        (proc / "cgroup").write_text("1:name=systemd:/ignored\n0::/user.slice/session/build.scope\n")
        mount = root / "with space"
        full_mount = root / "full"
        escaped = str(mount).replace(" ", r"\040")
        (proc / "mountinfo").write_text(
            f"10 8 0:35 /user.slice {escaped} rw - cgroup2 cgroup rw\n"
            f"11 8 0:35 / {full_mount} ro - cgroup2 cgroup rw\n")

        session = mount / "session"
        leaf = session / "build.scope"
        leaf.mkdir(parents=True)
        full_scope = full_mount / "user.slice/session/build.scope"
        full_scope.mkdir(parents=True)

        def memory(directory, high, maximum, current):
            for control, value in (("high", high), ("max", maximum), ("current", current)):
                (directory / f"memory.{control}").write_text(str(value) + "\n")

        memory(leaf, "max", 8192 * MIB, 200 * MIB)
        memory(session, "max", 3072 * MIB, 1024 * MIB)
        memory(mount, "max", "max", 2048 * MIB)
        memory(full_mount, 4096 * MIB, "max", 3072 * MIB)
        self.assertEqual(cgroup_memory_headroom(proc), 1024 * MIB)
        (full_mount / "memory.high").write_text("max\n")
        self.assertEqual(cgroup_memory_headroom(proc), 2048 * MIB)
        # Only inactive file cache is reclaimable for this estimate. Active
        # cache and anonymous memory continue to reduce the effective budget.
        stat = session / "memory.stat"
        stat.write_text(f"active_file {512 * MIB}\ninactive_file {256 * MIB}\n")
        self.assertEqual(cgroup_memory_headroom(proc), 2304 * MIB)
        stat.write_text("inactive_file invalid\n")
        self.assertEqual(cgroup_memory_headroom(proc), 2048 * MIB)
        (session / "memory.max").write_text("max\n")
        (leaf / "memory.max").write_text("max\n")
        self.assertIsNone(cgroup_memory_headroom(proc))

    def test_compiler_selection_preserves_default_cache_and_reuses_own_variant(self):
        clang = self.pipeline.clang
        clang.parent.mkdir(parents=True)
        clang.touch()
        program, data = self.pipeline.program, self.pipeline.data
        normal = Pipeline(program, data, {})
        gcc = Pipeline(program, data, {"SOTC_BUILD_CLANG": "0"})
        self.assertEqual(normal.work, data / "builds/fixture")
        self.assertEqual(gcc.work, normal.work / "gcc")
        self.assertEqual(Pipeline(program, data, {}, boot_name=PAL_BOOT).work, normal.work / "SCES-53326")
        self.assertEqual(Pipeline(program, data, {"SOTC_BUILD_CLANG": "0"}, boot_name=PAL_BOOT).work,
                         normal.work / "SCES-53326/gcc")

        clang_game = normal.work / "gamecore" / executable_name("game")
        clang_game.parent.mkdir()
        clang_game.write_bytes(b"legacy default game")
        clang_marker = normal.work / "complete.json"
        clang_marker.write_text(json.dumps({"sha256": hashlib.sha256(clang_game.read_bytes()).hexdigest()}))
        before = [path.stat().st_mtime_ns for path in (clang_game, clang_marker)]
        with patch.object(normal, "prepare_stages", side_effect=AssertionError("default cache should be reused")):
            self.assertEqual(normal.prepare(data / "disc"), clang_game)

        gcc_game = gcc.work / "gamecore" / executable_name("game")
        gcc_game.parent.mkdir()
        gcc_game.write_bytes(clang_game.read_bytes())
        gcc_marker = gcc.work / "complete.json"
        gcc_marker.write_bytes(clang_marker.read_bytes())

        def build_gcc(*args):
            gcc_game.write_bytes(b"game built with GCC")

        with patch.object(gcc, "generate_boot"), patch.object(gcc, "prepare_stages", side_effect=build_gcc) as build:
            self.assertEqual(gcc.prepare(data / "disc"), gcc_game)
            self.assertEqual(gcc.prepare(data / "disc"), gcc_game)
            build.assert_called_once()
        self.assertEqual(json.loads(gcc_marker.read_text())["compiler"], "gcc")
        self.assertEqual([path.stat().st_mtime_ns for path in (clang_game, clang_marker)], before)
        replaced = json.loads(gcc_marker.read_text())
        replaced["compiler"] = "clang"
        gcc_marker.write_text(json.dumps(replaced))
        with patch.object(gcc, "generate_boot"), patch.object(gcc, "prepare_stages", side_effect=build_gcc) as rebuild:
            self.assertEqual(gcc.prepare(data / "disc"), gcc_game)
            rebuild.assert_called_once()

        clang.unlink()
        fallback = Pipeline(program, data, {})
        self.assertEqual(fallback.work, gcc.work)
        with patch.object(fallback, "prepare_stages", side_effect=AssertionError("GCC cache should be reused")):
            self.assertEqual(fallback.prepare(data / "disc"), gcc_game)

    def completed_build(self, work, contents, **record):
        game = work / "gamecore" / executable_name("game")
        game.parent.mkdir(parents=True, exist_ok=True)
        game.write_bytes(contents)
        stamp = work / "complete.json"
        stamp.write_text(json.dumps({"sha256": hashlib.sha256(contents).hexdigest(), **record}))
        return game

    def test_preparation_prefers_the_current_id_then_uses_verified_predecessors_in_place(self):
        self.pipeline.clang.parent.mkdir(parents=True)
        self.pipeline.clang.touch()
        pipeline = Pipeline(self.pipeline.program, self.pipeline.data, {})
        recent, archived, unrelated = "a" * 24, "b" * 24, "c" * 24
        pipeline.manifest["compatible_build_ids"] = [recent, archived]
        builds = pipeline.work.parent
        self.completed_build(builds / recent, b"modified", build_id=recent, sha256="0" * 64)
        predecessor = self.completed_build(builds / archived, b"verified predecessor", build_id=archived)
        stamp = builds / archived / "complete.json"
        original = stamp.read_bytes()
        self.completed_build(builds / unrelated, b"verified unrelated", build_id=unrelated)
        with patch.object(pipeline, "generate_boot", side_effect=AssertionError("cache should be reused")):
            self.assertEqual(pipeline.prepare(pipeline.data / "disc"), predecessor)
            self.assertFalse((pipeline.work / "complete.json").exists())
            self.assertEqual(stamp.read_bytes(), original)
            current = self.completed_build(pipeline.work, b"verified current", build_id=pipeline.build_id)
            self.assertEqual(pipeline.prepare(pipeline.data / "disc"), current)

    def test_preparation_rebuilds_when_only_undeclared_or_mismatched_builds_exist(self):
        pipeline = self.pipeline
        recent, unrelated = "a" * 24, "b" * 24
        pipeline.manifest["compatible_build_ids"] = [recent, "../", unrelated.upper(), None, 5]
        builds = pipeline.work.parent.parent
        self.completed_build(builds / unrelated / "gcc", b"unrelated", build_id=unrelated, compiler="gcc")
        self.completed_build(builds / recent / "gcc", b"mismatched stamp", build_id=unrelated, compiler="gcc")

        def build(*args):
            self.completed_build(pipeline.work, b"new executable", compiler="gcc")

        with patch.object(pipeline, "generate_boot"), patch.object(pipeline, "prepare_stages", side_effect=build) as job:
            self.assertEqual(pipeline.prepare(pipeline.data / "disc"), pipeline.work / "gamecore" / executable_name("game"))
            job.assert_called_once()
        self.assertEqual(json.loads((pipeline.work / "complete.json").read_text())["build_id"], pipeline.build_id)

    @unittest.skipUnless(sys.platform == "linux", "PAL AOT is available in the Linux kit")
    def test_predecessor_keeps_the_edition_compiler_and_requested_pal_mode(self):
        self.pipeline.clang.parent.mkdir(parents=True)
        self.pipeline.clang.touch()
        pipeline = Pipeline(self.pipeline.program, self.pipeline.data, {}, boot_name=PAL_BOOT)
        recent, archived, fallback = "a" * 24, "b" * 24, "c" * 24
        pipeline.manifest.update(compatible_build_ids=[recent, archived, fallback], pal_vu1_aot=1)
        builds = pipeline.work.parent.parent
        self.completed_build(builds / recent, b"wrong edition", build_id=recent)
        self.completed_build(builds / recent / "SCES-53326/gcc", b"wrong compiler", build_id=recent, compiler="gcc",
                             pal_vu1_mode=PAL_VU1_AOT_MODE)
        interpreter = self.completed_build(builds / archived / "SCES-53326", b"PAL interpreter", build_id=archived)
        aot_fallback = self.completed_build(builds / fallback / "SCES-53326", b"PAL interpreter fallback",
                                           build_id=fallback, pal_vu1_mode="interpreter",
                                           pal_vu1_requested_mode=PAL_VU1_AOT_MODE)
        with (patch.object(pipeline, "generate_boot", side_effect=AssertionError("cache should be reused")),
              patch("pipeline.verified_images", return_value=[object()]) as verified):
            self.assertEqual(pipeline.prepare(pipeline.data / "disc"), aot_fallback)
            verified.return_value = []
            self.assertEqual(pipeline.prepare(pipeline.data / "disc"), interpreter)
