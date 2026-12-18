import unittest
from tools.performance_trace_summary import summarize


class PerformanceTraceSummaryTest(unittest.TestCase):
    def test_separates_stage_clock_and_context(self):
        result = summarize([
            "[frame-trace] idKind=render id=1 vblank=10 revision=1 stage=worker wallUs=3000 cpuUs=1000 steadyUs=5000",
            "[frame-trace] idKind=render id=2 vblank=12 revision=2 stage=worker wallUs=9000 cpuUs=n/a steadyUs=8000",
            "[frame-trace] idKind=host id=1 vblank=10 revision=1 stage=worker wallUs=1000 cpuUs=250 steadyUs=6000",
            "[gl-timer] context=render idKind=render id=1 vblank=10 revision=0 pass=worker gpuNs=2000000",
            "[gl-timer] context=render status=enabled",
            "[gl-timer] context=host status=unsupported",
            "[gl-timer] context=render dropped=2",
            "[unrelated] ignored",
        ])
        stages = {(row["id_kind"], row["stage"], row["metric"]): row for row in result["stages"]}
        self.assertEqual(stages["render", "worker", "wall"]["p95_ms"], 9)
        self.assertEqual(stages["render", "worker", "cpu"]["samples"], 1)
        self.assertEqual(stages["render", "worker", "gpu"]["p50_ms"], 2)
        self.assertEqual(stages["host", "worker", "wall"]["p50_ms"], 1)
        self.assertEqual(result["gpu_dropped_reports"], {"render": 2})
        self.assertEqual(result["gpu_timer_status"], {"render": ["enabled"], "host": ["unsupported"]})

    def test_empty_missing_and_bad_records(self):
        result = summarize([
            "[gl-timer] context=render pass=bloom gpuNs=-1",
            "[frame-trace] stage=worker wallUs=100",
            "[frame-trace] idKind=host stage=test wallUs=n/a cpuUs=n/a",
        ])
        self.assertEqual(result["stages"], [])
        self.assertEqual(result["unrecognized_diagnostic_records"], 2)


if __name__ == "__main__":
    unittest.main()
