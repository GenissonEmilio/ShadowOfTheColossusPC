"""Verify which completed USA and PAL caches the packaged manifest accepts."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch


def check_reuse(program, previous_id, recipe_refresh, runtime_refresh=False):
    sys.path[:0] = [str(program / "desktop"), str(Path(__file__).resolve().parents[1])]
    from pipeline import BOOT, PAL_BOOT, Pipeline, build_directory, executable_name

    env = dict(os.environ, SOTC_BUILD_CLANG="1")
    with tempfile.TemporaryDirectory(prefix="sotc prior cache ") as folder:
        data = Path(folder)
        for edition in (BOOT, PAL_BOOT):
            pipeline = Pipeline(program, data, env, boot_name=edition)
            if runtime_refresh:
                assert pipeline.build_id != previous_id
                assert "compatible_build_ids" not in pipeline.manifest
            elif recipe_refresh:
                assert pipeline.build_id != previous_id
                assert pipeline.manifest["compatible_build_ids"] == [previous_id]
            else:
                assert pipeline.build_id == previous_id
            work = build_directory(data, previous_id, edition, "clang")
            executable = work / "gamecore" / executable_name("game")
            executable.parent.mkdir(parents=True)
            payload = b"prior completed cache fixture"
            executable.write_bytes(payload)
            marker = work / "complete.json"
            marker.write_text(json.dumps({"sha256": hashlib.sha256(payload).hexdigest()}), encoding="utf-8")
            before = [path.stat().st_mtime_ns for path in (executable, marker)]
            if runtime_refresh:
                assert pipeline.prepared_game(None) is None
                with patch.dict(pipeline.manifest, {"compatible_build_ids": [previous_id]}):
                    assert pipeline.prepared_game(None) == executable
                print(f"Rejected stale {edition} executable for {previous_id}")
            else:
                assert pipeline.prepare(data / "disc fixture") == executable
                print(f"Reused unchanged {edition} cache for {previous_id}")
            assert [path.stat().st_mtime_ns for path in (executable, marker)] == before
            assert not pipeline.log.exists()


if __name__ == "__main__":
    check_reuse(Path(sys.argv[1]), os.environ["COMPILER_BUILD_ID"],
                os.environ.get("COMPILER_REFRESH_RECIPE") == "true",
                os.environ.get("COMPILER_REFRESH_RUNTIME") == "true")
