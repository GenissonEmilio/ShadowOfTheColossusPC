import csv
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

    def write_trace(self, renderer="opengl", skip=None, gs_at=None):
        counts = dict(host=0, real=0, generated=0, repeated=0)
        with self.trace_path.open("w", newline="", encoding="ascii") as stream:
            writer = csv.DictWriter(stream, fieldnames=benchmark.TRACE_COLUMNS)
            writer.writeheader()
            for index in range(125):
                counts["host"] += 1
                kind = "repeated" if 63 <= index <= 68 else "real"
                counts[kind] += 1
                if index != skip:
                    writer.writerow(dict(renderer=renderer, time_us=index * 10_000, vblank=index,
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
                                "[vulkan] FB_ONLY shared edge groups enabled\n"
                                "[graphics] Vulkan draw ownership transfer enabled\n"
                                "[graphics] Vulkan worker above-normal priority enabled\n"
                                "[vulkan] Windows render thread cycle profile enabled\n"
                                "[vulkan] bounded deferred texture release enabled\n"
                                "[vulkan] non-transient geometry command pool enabled\n"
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


if __name__ == "__main__":
    unittest.main()
