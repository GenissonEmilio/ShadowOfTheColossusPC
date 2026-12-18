import csv
import copy
import io
import json
import os
import hashlib
from contextlib import redirect_stdout
from types import SimpleNamespace
from unittest.mock import patch
from pathlib import Path
import tempfile
import unittest

from tools import desktop_render_benchmark as benchmark


class DesktopRendererBenchmarkTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.run_directory = Path(temporary.name)
        self.trace_path = self.run_directory / "presentation.csv"

    def write_trace(self, renderer="opengl", skip=None, gs_at=None, *, path=None, tick_us=10000):
        counts = dict(host=0, real=0, generated=0, repeated=0)
        with (path or self.trace_path).open("w", newline="", encoding="ascii") as stream:
            writer = csv.DictWriter(stream, fieldnames=benchmark.TRACE_COLUMNS)
            writer.writeheader()
            for index in range(125):
                counts["host"] += 1
                kind = "repeated" if 63 <= index <= 68 else "real"
                counts[kind] += 1
                if index != skip:
                    writer.writerow(dict(renderer=renderer, time_us=index * tick_us, vblank=index,
                                         submissions=index, native=int(index != gs_at), **counts))

    def test_distinguishes_real_presentation_and_simulation_rates(self):
        self.write_trace()
        rows = benchmark.read_trace(self.trace_path, "opengl")
        measured = benchmark.region_metrics(rows, 1, 124, 100)
        self.assertEqual(measured["presented_fps"], 100)
        self.assertEqual(measured["game_submissions_fps"], 100)
        self.assertAlmostEqual(measured["real_fps"] + measured["repeated_fps"], 100)
        self.assertEqual(measured["generated_fps"], 0)
        self.assertEqual(measured["real_gap_p95_ms"], 10)
        self.assertEqual(measured["real_gap_p99_ms"], 10)
        self.assertEqual(measured["real_gap_max_ms"], 70)
        self.assertEqual(measured["real_gaps_over_50_ms"], 1)

    def test_rejects_missing_sample_and_backend_fallback(self):
        self.write_trace(skip=30)
        with self.assertRaisesRegex(ValueError, "Missing or non-monotonic"):
            benchmark.read_trace(self.trace_path, "opengl")
        log = "[sotc] GAMECORE entered\n[graphics] active=opengl\n[run] exiting loop\n"
        (self.run_directory / "last-game.log").write_text(log, encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Hidden direct Vulkan presentation did not activate"):
            benchmark.summarize_run(self.run_directory, {}, "vulkan", "GPU", "SCUS-97472")
        log = ("[sotc] GAMECORE entered\n[graphics] active=vulkan mode=direct hidden=1\n"
               "[graphics] Vulkan direct output failed; using the compatibility GS picture\n[run] exiting loop\n")
        (self.run_directory / "last-game.log").write_text(log, encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "presentation fell back"):
            benchmark.summarize_run(self.run_directory, {}, "vulkan", "GPU", "SCUS-97472")

    def test_compares_only_matched_native_scenes(self):
        scene = {"name": "motion", "begin": {"entry": 2}, "end": {"entry": 2, "event": "released"}}
        route = {"required_pressed": [2], "regions": [scene], "expected_guest_hz": 59.94}
        common = ("[sotc] GAMECORE entered\n"
                  "[input] entry 2 pressed at frame 1 vblank 1\n"
                  "[stats] guestHz=59.94\n"
                  "[input] entry 2 released at frame 123 vblank 124\n"
                  "[run] exiting loop\n")
        self.write_trace(gs_at=50)
        log = self.run_directory / "last-game.log"
        log.write_text(common + "[graphics] active=opengl\nINFO:   > Renderer: Test GPU\n", encoding="utf-8")
        opengl = benchmark.summarize_run(self.run_directory, route, "opengl", "Test GPU", "SCUS-97472")
        self.assertFalse(opengl["vulkan_present_pacing"])
        self.assertFalse(opengl["vulkan_alpha_groups"])
        self.assertFalse(opengl["vulkan_texture_set_cache"])
        self.assertEqual(opengl["vulkan_experiments"], [])
        self.write_trace(renderer="vulkan")
        log.write_text(common + "[graphics] active=vulkan mode=direct scope=native present=fifo hidden=1\n"
                                "[graphics] Vulkan vsync=0 present=immediate\n"
                                "[graphics] Vulkan paced presentation enabled\n"
                                "[vulkan] FB_ONLY alpha phase pairing enabled\n"
                                "[vulkan] FB_ONLY disjoint alpha groups enabled\n"
                                "[vulkan] persistent texture descriptors enabled\n"
                                "[vulkan] geometry binding cache enabled\n"
                                "[vulkan] batched texture uploads enabled\n"
                                "[vulkan] transient buffer page reuse enabled\n"
                                "[vulkan] stable draw buckets enabled\n"
                                "[graphics] Vulkan bounded render queue enabled\n"
                                "[vulkan] production stage profile enabled\n"
                                "[vulkan] draw preparation sampling enabled\n"
                                "[vulkan] CPU-cached mesh memory preferred\n"
                                "[vulkan] vertex page bindings enabled\n"
                                "[vulkan] geometry GPU timestamps enabled\n"
                                "[vulkan] presentation stages trace enabled\n"
                                "[vulkan] immediate pacing recovery enabled\n"
                                "[vulkan] FB_ONLY strip boundary detection enabled\n"
                                "[graphics] Vulkan draw ownership transfer enabled\n"
                                "[graphics] Vulkan worker above-normal priority enabled\n"
                                "[vulkan] Windows render thread cycle profile enabled\n"
                                "[vulkan] bounded deferred texture release enabled\n"
                                "[vulkan] geometry prototype on Test GPU (vendor=0x10de)\n", encoding="utf-8")
        vulkan = benchmark.summarize_run(self.run_directory, route, "vulkan", "Test GPU", "SCUS-97472")
        self.assertEqual(vulkan["vulkan_present_modes"], ["immediate"])
        self.assertTrue(vulkan["vulkan_alpha_pair"])
        self.assertTrue(vulkan["vulkan_alpha_groups"])
        self.assertTrue(vulkan["vulkan_present_pacing"])
        self.assertTrue(vulkan["vulkan_texture_set_cache"])
        self.assertEqual(vulkan["vulkan_experiments"], list(benchmark.VULKAN_EXPERIMENTS))
        matrix = benchmark.matrix_metrics([opengl, vulkan], route)["motion"]
        self.assertIn("includes GS pictures", matrix["comparison_issue"])
        self.assertNotIn("vulkan_minus_opengl", matrix)
        opengl["regions"]["motion"]["native_real_presentations"] += 1
        matrix = benchmark.matrix_metrics([opengl, vulkan], route)["motion"]
        self.assertEqual(matrix["vulkan_minus_opengl"]["real_fps"], 0)

    def test_gain_check_requires_matched_scenes_and_frame_pacing(self):
        with self.assertRaisesRegex(ValueError, "No matched native"):
            benchmark.verify_vulkan_gain({"corridor": {}})
        deltas = {"real_fps": 2, "real_gap_p95_ms": 0, "real_gap_p99_ms": -1}
        matrix = {"corridor": {"vulkan_minus_opengl": deltas}}
        benchmark.verify_vulkan_gain(matrix)
        deltas["real_gap_p99_ms"] = 1
        with self.assertRaisesRegex(ValueError, "regressed p95 or p99"):
            benchmark.verify_vulkan_gain(matrix)
        deltas["real_fps"] = -1
        with self.assertRaisesRegex(ValueError, "did not improve"):
            benchmark.verify_vulkan_gain(matrix)


    def patch_samples(self):
        self.write_trace()
        route = {"regions": [{"name": "battle", "begin": 1, "end": 124}]}
        baseline = benchmark.region_metrics(benchmark.read_trace(self.trace_path, "opengl"), 1, 124, 100)
        self.write_trace(tick_us=8_000)
        candidate = benchmark.region_metrics(benchmark.read_trace(self.trace_path, "opengl"), 1, 124, 100)
        rows = [dict(renderer="opengl", gpu="Test GPU", guest_hz_observed=[59.94],
                     arm=label, regions={"battle": copy.deepcopy(metrics)})
                for label, metrics in [("A", baseline), ("B", candidate)] for _ in range(3)]
        return route, rows

    def test_patch_matrix_keeps_same_renderer_arms_separate(self):
        route, results = self.patch_samples()
        matrix = benchmark.patch_matrix_metrics(results, route)
        battle = matrix["battle"]
        self.assertEqual(battle["arms"]["A"]["count"], 3)
        self.assertEqual(battle["arms"]["B"]["count"], 3)
        self.assertGreater(battle["candidate_minus_baseline"]["real_fps"], 0)
        self.assertLess(battle["candidate_minus_baseline"]["real_gap_p99_ms"], 0)
        benchmark.verify_patch_gain(matrix)
        results[-1]["gpu"] = "Test GPU different device"
        battle = benchmark.patch_matrix_metrics(results, route)["battle"]
        self.assertIn("different adapters", battle["comparison_issue"])
        self.assertNotIn("candidate_minus_baseline", battle)

    def test_patch_gate_handles_noise_and_pacing_regressions(self):
        route, rows = self.patch_samples()
        rows[-1]["regions"]["battle"]["real_gap_p99_ms"] = 90
        rows[-2]["regions"]["battle"]["real_gap_p99_ms"] = 100
        with self.assertRaisesRegex(ValueError, "regressed p95 or p99"):
            benchmark.verify_patch_gain(benchmark.patch_matrix_metrics(rows, route))
        route, rows = self.patch_samples()
        for row in rows[3:]:
            row["regions"]["battle"] = copy.deepcopy(rows[0]["regions"]["battle"])
        rows[3]["regions"]["battle"]["real_fps"] *= 1.001
        rows[4]["regions"]["battle"]["real_fps"] *= 1.001
        with self.assertRaisesRegex(ValueError, "threshold and observed variation"):
            benchmark.verify_patch_gain(benchmark.patch_matrix_metrics(rows, route))

    def test_patch_rejects_mismatched_progress_scope_and_coverage(self):
        route, rows = self.patch_samples()
        rows[-1]["regions"]["battle"]["end_vblank_exclusive"] += 10
        with self.assertRaisesRegex(ValueError, "No matched"):
            benchmark.verify_patch_gain(benchmark.patch_matrix_metrics(rows, route))
        route, rows = self.patch_samples()
        rows[-1]["regions"]["battle"]["native_real_presentations"] -= 1
        self.assertIn("presentation scope", benchmark.patch_matrix_metrics(rows, route)["battle"]["comparison_issue"])
        route, rows = self.patch_samples()
        rows[-1]["regions"]["battle"]["first_sample_vblank"] += 10
        self.assertIn("sample coverage", benchmark.patch_matrix_metrics(rows, route)["battle"]["comparison_issue"])
        route, rows = self.patch_samples()
        route["required_pressed"] = [0]
        for row in rows:
            row["input_events"] = [{"entry": 0, "action": "pressed", "vblank": 10}]
        rows[-1]["input_events"][0]["vblank"] += 5
        self.assertIn("marker offsets", benchmark.patch_matrix_metrics(rows, route)["battle"]["comparison_issue"])
        route, rows = self.patch_samples()
        route["regions"][0]["start_vblank_tolerance"] = 2
        for key in ("begin_vblank", "end_vblank_exclusive", "first_sample_vblank", "last_sample_vblank"):
            rows[-1]["regions"]["battle"][key] += 5
        self.assertIn("VBlank start", benchmark.patch_matrix_metrics(rows, route)["battle"]["comparison_issue"])

    def test_checkpoint_routes_require_correct_card_and_markers(self):
        route = {"campaign": "SCUS-97472", "stop_vblank": 124,
                 "memcard_sha256": "a" * 64, "input": ["1v:WAIT:2v"],
                 "required_pressed": [0], "required_released": [0],
                 "regions": [{"name": "scene", "begin": {"entry": 0},
                              "end": 124, "picture_scope": "native"}]}
        benchmark.validate_route(route, "SCUS-97472", "a" * 64)
        with self.assertRaisesRegex(ValueError, "does not match checkpoint"):
            benchmark.validate_route(route, "SCUS-97472", "b" * 64)
        with self.assertRaisesRegex(ValueError, "release markers"):
            benchmark.read_events("[input] entry 0 pressed at frame 1 vblank 1", [0], [0])
        route["input"] = ["1v:SNAP:2v"]
        with self.assertRaisesRegex(ValueError, "Unsupported input entry"):
            benchmark.validate_route(route, "SCUS-97472", "a" * 64)

    def test_patch_cli_synthetic_complete_matrix(self):
        game = self.run_directory / "baseline.exe"
        candidate = self.run_directory / "candidate.exe"
        boot = self.run_directory / "SCUS_974.72"
        card = self.run_directory / "memory-card.ps2"
        route_file = self.run_directory / "checkpoint.json"
        output = self.run_directory / "out"
        for path, content in ((game, b"baseline"), (candidate, b"candidate"), (boot, b"synthetic"),
                              (card, b"checkpoint")):
            path.write_bytes(content)
        route_file.write_text(json.dumps({
            "campaign": "SCUS-97472", "expected_guest_hz": 59.94, "stop_vblank": 124,
            "memcard_sha256": hashlib.sha256(card.read_bytes()).hexdigest(),
            "input": ["1v:WAIT:2v"], "required_pressed": [0], "required_released": [0],
            "regions": [{"name": "battle", "begin": 1, "end": 124,
                         "picture_scope": "native"}],
        }), encoding="utf-8")

        started = []
        def launch(command, *, cwd, env, stdout, **kwargs):
            self.assertIn(command[0], (str(game), str(candidate)))
            self.assertEqual(env["SOTC_GRAPHICS_API"], "opengl")
            self.assertNotIn("PS2X_HIDDEN_WINDOW", env)
            self.assertNotIn("SOTC_FAKE_INHERITED", env)
            self.assertEqual(env["PS2X_INPUT_SCRIPT"], "1v:WAIT:2v")
            copied_card = cwd / "memcards" / "Mcd001.ps2"
            self.assertEqual(copied_card.read_bytes(), b"checkpoint")
            copied_card.write_bytes(b"modified during synthetic execution")
            settings = (cwd / "celosia_settings.cfg").read_text()
            for pair in ("fullscreen=1", "vsync=1", "fxaa=1", "cap30=1", "upscale_fsr=1", "render_scale=1.25"):
                self.assertIn(pair, settings)
            self.assertLess(settings.index("quality_preset=1"), settings.index("fxaa=1"))
            self.write_trace(path=cwd / "presentation.csv", tick_us=10000 if command[0] == str(game) else 8000)
            stdout.write(
                b"[sotc] GAMECORE entered\n[graphics] active=opengl\nINFO: > Renderer: Test GPU\n"
                b"[input] entry 0 pressed at frame 1 vblank 1\n"
                b"[input] entry 0 released at frame 3 vblank 3\n"
                b"[stats] guestHz=59.94\n[run] exiting loop\n"
                b"[benchmark-settings] render_scale=1.25 fxaa=1 upscale_fsr=1 cap30=1 vsync=1 fullscreen=1 "
                b"hidden=0 frame_generation=0 window_resolution=4\n")
            started.append(cwd.name)
            return SimpleNamespace(returncode=0)

        argv = ["benchmark", "--game", str(game), "--candidate-game", str(candidate), "--boot", str(boot),
                "--memcard", str(card), "--route", str(route_file), "--out", str(output), "--gpu", "Test GPU",
                "--window", "fullscreen", "--vsync", "--fxaa", "--cap30", "--fsr", "--render-scale", "1.25",
                "--cooldown", "0", "--require-patch-gain", "--baseline-commit", "old", "--candidate-commit", "new"]
        with patch("sys.argv", argv), patch.dict(os.environ, {"SOTC_FAKE_INHERITED": "1"}), \
                patch.object(benchmark.subprocess, "run", side_effect=launch), \
                patch.object(benchmark.platform, "platform", return_value="synthetic"), \
                patch.object(benchmark.platform, "processor", return_value="synthetic"), redirect_stdout(io.StringIO()):
            benchmark.main()
        self.assertEqual(started[:2], ["warmup-A", "warmup-B"])
        self.assertEqual(len(started), 8)
        self.assertEqual(card.read_bytes(), b"checkpoint")
        summary = json.loads((output / "summary.json").read_text())
        self.assertEqual(summary["inputs"]["mode"], "patch")
        self.assertEqual(summary["inputs"]["sequence"], "ABBAAB")
        self.assertEqual(summary["inputs"]["arms"]["B"]["declared_commit"], "new")
        self.assertNotEqual(summary["inputs"]["arms"]["A"]["game_sha256"],
                            summary["inputs"]["arms"]["B"]["game_sha256"])
        self.assertEqual(len(summary["runs"]), 6)
        self.assertTrue(all(run["renderer"] == "opengl" for run in summary["runs"]))
        self.assertEqual(summary["scenes"]["battle"]["arms"]["B"]["count"], 3)
        self.assertGreater(summary["scenes"]["battle"]["candidate_minus_baseline"]["real_fps"], 0)
        self.assertEqual(summary["runs"][0]["settings_observed"]["fxaa"], "1")


if __name__ == "__main__":
    unittest.main()
