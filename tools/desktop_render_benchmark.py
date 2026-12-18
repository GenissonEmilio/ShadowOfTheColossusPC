#!/usr/bin/env python3
"""Compare prepared desktop games on matched scripted routes (API or patch A/B)."""

import argparse
import csv
import hashlib
import json
import math
import os
import platform
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import time


RENDERERS = {"A": "opengl", "B": "vulkan"}
CAMPAIGNS = {"SCUS_974.72": "SCUS-97472", "SCES_533.26": "SCES-53326"}
INPUT_EVENT = re.compile(r"\[input\] entry (\d+) (pressed|released) at frame (\d+) vblank (\d+)")
GL_DEVICE = re.compile(r"^.*> Renderer:\s*(.+)$", re.M)
VK_DEVICE = re.compile(r"^\[vulkan\] geometry (?:prototype )?on (.+)$", re.M)
TRACE_COLUMNS = ["renderer", "time_us", "vblank", "submissions", "host", "real", "generated", "repeated", "native"]
METRICS = ("game_submissions_fps", "presented_fps", "real_fps", "generated_fps", "repeated_fps",
           "real_gap_p50_ms", "real_gap_p95_ms", "real_gap_p99_ms", "real_gap_max_ms",
           "real_gaps_over_50_ms", "real_gaps_over_100_ms")
VULKAN_EXPERIMENTS = {
    "vulkan_bind_cache": ("SOTC_VULKAN_BIND_CACHE", "[vulkan] geometry binding cache enabled",
                          "Reuse matching Vulkan geometry bindings"),
    "vulkan_upload_batch": ("SOTC_VULKAN_UPLOAD_BATCH", "[vulkan] batched texture uploads enabled",
                            "Batch Vulkan texture upload barriers"),
    "vulkan_reuse_pages": ("SOTC_VULKAN_REUSE_PAGES", "[vulkan] transient buffer page reuse enabled",
                           "Keep a bounded cache of retired Vulkan buffer pages"),
    "vulkan_draw_order": ("SOTC_VULKAN_DRAW_ORDER", "[vulkan] stable draw buckets enabled",
                          "Use stable Vulkan draw buckets by layer"),
    "vulkan_worker_queue": ("SOTC_VULKAN_WORKER_QUEUE", "[graphics] Vulkan bounded render queue enabled",
                            "Allow one waiting frame on the experimental Vulkan worker"),
    "vulkan_production_profile": ("SOTC_VULKAN_PRODUCTION_PROFILE", "[vulkan] production stage profile enabled",
                                  "Measure Vulkan production stages without per-triangle probes"),
    "vulkan_draw_prep_profile": ("SOTC_VULKAN_DRAW_PREP_PROFILE", "[vulkan] draw preparation sampling enabled",
                                 "Sample Vulkan draw preparation substeps"),
    "vulkan_cached_mesh_memory": ("SOTC_VULKAN_CACHED_MESH_MEMORY", "[vulkan] CPU-cached mesh memory preferred",
                                  "Prefer CPU-cached memory for Vulkan geometry when available on the same heap"),
    "vulkan_vertex_pages": ("SOTC_VULKAN_VERTEX_PAGES", "[vulkan] vertex page bindings enabled",
                            "Reuse Vulkan vertex bindings across slices of the same page"),
    "vulkan_geometry_timestamps": ("SOTC_VULKAN_GEOMETRY_TIMESTAMPS", "[vulkan] geometry GPU timestamps enabled",
                                   "Record GPU geometry duration without waiting for timestamp queries"),
    "vulkan_present_stages": ("SOTC_VULKAN_PRESENT_STAGES", "[vulkan] presentation stages trace enabled",
                              "Record Vulkan fences, acquire, command recording, queue waits and driver calls"),
    "vulkan_pacing_recover": ("SOTC_VULKAN_PACING_RECOVER", "[vulkan] immediate pacing recovery enabled",
                              "Avoid restarting the pacing lead after a late Vulkan frame"),
    "vulkan_alpha_strips": ("SOTC_VULKAN_ALPHA_STRIPS", "[vulkan] FB_ONLY strip boundary detection enabled",
                            "Skip redundant projections in expanded Vulkan alpha strips"),
    "vulkan_draw_transfer": ("SOTC_VULKAN_DRAW_TRANSFER", "[graphics] Vulkan draw ownership transfer enabled",
                              "Transfer the completed draw list to the desktop Vulkan backend"),
    "vulkan_worker_priority": ("SOTC_VULKAN_WORKER_PRIORITY", "[graphics] Vulkan worker above-normal priority enabled",
                                "Test above-normal priority for the Windows Vulkan render worker"),
    "vulkan_cpu_cycles": ("SOTC_VULKAN_CPU_CYCLES", "[vulkan] Windows render thread cycle profile enabled",
                           "Measure scheduled CPU cycles in the Windows render worker"),
    "vulkan_defer_texture_release": ("SOTC_VULKAN_DEFER_TEXTURE_RELEASE", "[vulkan] bounded deferred texture release enabled",
                                    "Spread texture destruction over frames after Vulkan has retired their GPU use"),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def read_trace(path, renderer):
    last = None
    rows = []
    with path.open(newline="", encoding="ascii") as stream:
        reader = csv.DictReader(stream)
        require(reader.fieldnames == TRACE_COLUMNS, f"Unexpected CSV columns in {path}")
        for number, raw in enumerate(reader, 2):
            require(raw["renderer"] == renderer and None not in raw and all(raw.values()),
                    f"Unexpected renderer or incomplete row in {path}:{number}")
            row = {name: int(raw[name]) for name in TRACE_COLUMNS[1:]}
            require(all(value >= 0 for value in row.values()) and
                    row["native"] in (0, 1) and
                    row["host"] == row["real"] + row["generated"] + row["repeated"],
                    f"Inconsistent presentation counters in {path}:{number}")
            if last:
                monotonic = all(row[name] >= last[name] for name in TRACE_COLUMNS[1:-1])
                require(monotonic and row["host"] == last["host"] + 1 and
                        all(row[name] - last[name] in (0, 1) for name in ("real", "generated", "repeated")),
                        f"Missing or non-monotonic presentation in {path}:{number}")
            else:
                require(row["host"] == 1, f"Trace must start at the first presentation in {path}")
            rows.append(row)
            last = row
    require(len(rows) > 1, f"Insufficient presentations in {path}")
    return rows


def read_events(log, required, required_released=()):
    events = {}
    for entry, action, frame, vblank in INPUT_EVENT.findall(log):
        events.setdefault((int(entry), action), {"frame": int(frame), "vblank": int(vblank)})
    missing = [entry for entry in required if (entry, "pressed") not in events]
    require(not missing, f"Required input markers did not execute: {missing}")
    missing_released = [entry for entry in required_released if (entry, "released") not in events]
    require(not missing_released, f"Required input release markers did not execute: {missing_released}")
    return events


def resolve(bound, events):
    if isinstance(bound, int):
        return bound
    key = (bound["entry"], bound.get("event", "pressed"))
    require(key in events, f"Missing scene anchor {key}")
    return events[key]["vblank"] + bound.get("offset", 0)


def region_metrics(rows, begin, end, minimum_real):
    require(rows[0]["vblank"] < begin < end <= rows[-1]["vblank"],
            f"Trace does not bracket scene [{begin}, {end}): {rows[0]['vblank']}..{rows[-1]['vblank']}")
    samples = [row for row in rows if begin <= row["vblank"] < end]
    require(len(samples) > 1, f"Too few presentations inside [{begin}, {end})")
    first, last = samples[0], samples[-1]
    elapsed = (last["time_us"] - first["time_us"]) / 1_000_000
    require(elapsed > 0, "Scene samples span zero seconds")

    # Compare in-scene delivered images. A gap crossing an unmeasured scene
    # boundary cannot be assigned to either scene.
    real = [b for a, b in zip(rows, rows[1:]) if begin <= b["vblank"] < end and b["real"] > a["real"]]
    real_times = [sample["time_us"] for sample in real]
    require(len(real_times) >= minimum_real,
            f"Only {len(real_times)} new images inside [{begin}, {end}); minimum is {minimum_real}")
    gaps = sorted((b - a) / 1000 for a, b in zip(real_times, real_times[1:]))
    return {
        "begin_vblank": begin,
        "end_vblank_exclusive": end,
        "first_sample_vblank": first["vblank"],
        "last_sample_vblank": last["vblank"],
        "duration_seconds": elapsed,
        "game_submissions": last["submissions"] - first["submissions"],
        "game_submissions_fps": (last["submissions"] - first["submissions"]) / elapsed,
        "presented_fps": (last["host"] - first["host"]) / elapsed,
        "real_fps": (last["real"] - first["real"]) / elapsed,
        "generated_fps": (last["generated"] - first["generated"]) / elapsed,
        "repeated_fps": (last["repeated"] - first["repeated"]) / elapsed,
        "native_real_presentations": sum(sample["native"] for sample in real),
        "real_presentations": len(real),
        "real_gap_count": len(gaps),
        "real_gap_p50_ms": statistics.median(gaps),
        "real_gap_p95_ms": gaps[math.ceil(len(gaps) * 0.95) - 1],
        "real_gap_p99_ms": gaps[math.ceil(len(gaps) * 0.99) - 1],
        "real_gap_max_ms": gaps[-1],
        "real_gaps_over_50_ms": sum(gap > 50 for gap in gaps),
        "real_gaps_over_100_ms": sum(gap > 100 for gap in gaps),
    }


def picture_scope(region):
    if region["native_real_presentations"] == region["real_presentations"]:
        return "native"
    return "gs" if region["native_real_presentations"] == 0 else "mixed"


def summarize_run(run, route, renderer, gpu, campaign, *, hidden=True):
    log = (run / "last-game.log").read_text(encoding="utf-8", errors="replace")
    marker = "[sotc] PAL GAMECORE entered" if campaign == "SCES-53326" else "[sotc] GAMECORE entered"
    require(marker in log and "[run] exiting loop" in log, f"GAMECORE or clean shutdown marker missing in {run}")
    graphics = re.findall(r"^\[graphics\] active=(\S+)(.*)$", log, re.M)
    if renderer == "vulkan":
        require(any(api == renderer and {"mode=direct", f"hidden={int(hidden)}"} <= set(info.split())
                    for api, info in graphics),
                f"{'Hidden' if hidden else 'Visible'} direct Vulkan presentation did not activate in {run}")
        require(not any(api == "opengl" for api, _ in graphics) and "Vulkan direct output failed" not in log,
                f"Direct Vulkan presentation fell back during {run}")
    else:
        require(any(api == renderer for api, _ in graphics) and not any(api == "vulkan" for api, _ in graphics),
                f"OpenGL presentation did not activate in {run}")
    devices = list(dict.fromkeys(value.strip() for value in
                                 (VK_DEVICE if renderer == "vulkan" else GL_DEVICE).findall(log)))
    require(devices and all(gpu.casefold() in value.casefold() for value in devices),
            f"Requested GPU {gpu!r} missing or adapter changed in {run}")
    require(len({value.casefold() for value in devices}) == 1, f"Multiple devices reported in {run}")
    rate = re.findall(r"\bguestHz=([0-9.]+)", log)
    expected_rate = route.get("expected_guest_hz")
    if expected_rate is not None:
        require(rate and float(rate[-1]) == expected_rate,
                f"Expected guest rate {expected_rate} Hz, got {rate[-1] if rate else 'no sample'} in {run}")
    require("[benchmark]" not in log, f"Runtime reported a benchmark trace failure in {run}")
    events = read_events(log, route.get("required_pressed", ()), route.get("required_released", ()))
    rows = read_trace(run / "presentation.csv", renderer)
    require(rows[-1]["generated"] == 0, f"Unexpected generated frames in {run}")
    # A manual close or early exit can otherwise satisfy a route whose measured
    # regions all precede the end. Permit the final VBlank to occur just after
    # the last present (the host checks its exit condition between presents).
    if "stop_vblank" in route:
        require(rows[-1]["vblank"] >= route["stop_vblank"] - route.get("stop_vblank_tolerance", 4),
                f"Trace ended before the requested guest stop VBlank in {run}")
    regions = {}
    for scene in route["regions"]:
        begin = resolve(scene["begin"], events)
        end = resolve(scene["end"], events)
        required = scene.get("minimum_presentations", 100)
        region = region_metrics(rows, begin, end, required)
        scope = picture_scope(region)
        for marker in scene.get("match_markers", ()):
            key = (marker["entry"], marker.get("event", "pressed"))
            require(key in events and begin <= events[key]["vblank"] <= end,
                    f"Missing matching scene event {key} in {run}")
        if scene.get("picture_scope") not in (None, "any"):
            require(scope == scene["picture_scope"],
                    f"Scene {scene['name']} expected {scene['picture_scope']} pictures, got {scope} in {run}")
        regions[scene["name"]] = region
    return {
        "renderer": renderer,
        "gpu": devices[0],
        "graphics_log": [f"{api}{info}" for api, info in graphics],
        "vulkan_present_modes": list(dict.fromkeys(re.findall(r"^\[graphics\] Vulkan vsync=\d+ present=(\w+)$", log, re.M))),
        "guest_hz_observed": list(dict.fromkeys(float(value) for value in rate)),
        "input_events": [dict(entry=entry, action=action, **event) for (entry, action), event in events.items()],
        "vulkan_diagnostics": list(dict.fromkeys(re.findall(r"^\[vulkan\] geometry prototype: (.+)$", log, re.M))),
        "vulkan_alpha_pair": "[vulkan] FB_ONLY alpha phase pairing enabled" in log,
        "vulkan_alpha_groups": "[vulkan] FB_ONLY disjoint alpha groups enabled" in log,
        "vulkan_present_pacing": "[graphics] Vulkan paced presentation enabled" in log,
        "vulkan_texture_set_cache": "[vulkan] persistent texture descriptors enabled" in log,
        "vulkan_experiments": [option for option, (_, marker, _) in VULKAN_EXPERIMENTS.items()
                               if marker in log],
        "regions": regions,
    }


def matrix_metrics(results, route):
    matrix = {}
    for scene in route["regions"]:
        name = scene["name"]
        arms = {}
        for renderer in RENDERERS.values():
            runs = [result["regions"][name] for result in results if result["renderer"] == renderer]
            if runs:
                arms[renderer] = {metric: statistics.median(run[metric] for run in runs) for metric in METRICS}
        matrix[name] = {"medians": arms}
        regions = [result["regions"][name] for result in results]
        boundaries = [(region["begin_vblank"], region["end_vblank_exclusive"]) for region in regions]
        matrix[name]["guest_vblank_bounds"] = boundaries
        spans = [end - begin for begin, end in boundaries]
        spread = max(spans) - min(spans)
        matrix[name]["scene_vblank_span_spread"] = spread
        if set(arms) == set(RENDERERS.values()):
            if any(region["native_real_presentations"] != region["real_presentations"] for region in regions):
                matrix[name]["comparison_issue"] = "The measured region includes GS pictures outside Vulkan's native scope"
            elif spread > scene.get("vblank_span_tolerance", 2):
                matrix[name]["comparison_issue"] = "The measured guest VBlank span differs across runs"
            else:
                a, b = arms["opengl"], arms["vulkan"]
                matrix[name]["vulkan_minus_opengl"] = {metric: b[metric] - a[metric] for metric in METRICS}
    return matrix


def patch_matrix_metrics(results, route):
    """Match two builds of the same renderer; never pool by renderer name."""
    matrix = {}
    for scene in route["regions"]:
        name = scene["name"]
        by_arm = {label: [run for run in results if run["arm"] == label] for label in ("A", "B")}
        stats = {}
        for label, runs in by_arm.items():
            samples = [run["regions"][name] for run in runs]
            if samples:
                stats[label] = {
                    "count": len(samples),
                    "medians": {metric: statistics.median(s[metric] for s in samples) for metric in METRICS},
                    "min": {metric: min(s[metric] for s in samples) for metric in METRICS},
                    "max": {metric: max(s[metric] for s in samples) for metric in METRICS},
                }
        regions = [run["regions"][name] for run in results]
        bounds = [(region["begin_vblank"], region["end_vblank_exclusive"]) for region in regions]
        spans = [end - begin for begin, end in bounds]
        measurement = matrix[name] = {
            "arms": stats,
            "guest_vblank_bounds": bounds,
            "scene_vblank_span_spread": max(spans) - min(spans),
        }
        if set(stats) != {"A", "B"}:
            continue
        # Identical API means the renderer string should identify the exact
        # same adapter; a common substring alone could match multiple devices.
        if len({run["renderer"] for run in results}) != 1:
            measurement["comparison_issue"] = "The two builds used different renderers"
        elif len({run["gpu"].casefold() for run in results}) != 1:
            measurement["comparison_issue"] = "The two builds used different adapters"
        elif len({tuple(run["guest_hz_observed"]) for run in results}) != 1:
            measurement["comparison_issue"] = "The guest refresh-rate history differs across runs"
        elif measurement["scene_vblank_span_spread"] > scene.get("vblank_span_tolerance", 2):
            measurement["comparison_issue"] = "The measured guest VBlank span differs across runs"
        elif ("start_vblank_tolerance" in scene and
              max(begin for begin, _ in bounds) - min(begin for begin, _ in bounds) > scene["start_vblank_tolerance"]):
            measurement["comparison_issue"] = "The measured guest VBlank start differs across runs"
        elif len({picture_scope(region) for region in regions}) != 1:
            measurement["comparison_issue"] = "The two builds did not measure the same native/GS presentation scope"
        else:
            fractions = [r["native_real_presentations"] / r["real_presentations"] for r in regions]
            if max(fractions) - min(fractions) > scene.get("native_fraction_tolerance", 0.05):
                measurement["comparison_issue"] = "The native/GS picture mix differs across runs"
                continue
            # Required events that fall inside a region should match its
            # relative progress, even when a loading-dependent anchor shifts
            # the whole scene in the absolute guest VBlank timeline.
            wanted = {(i, "pressed") for i in route.get("required_pressed", ())}
            wanted.update((i, "released") for i in route.get("required_released", ()))
            for marker in scene.get("match_markers", ()):
                wanted.add((marker["entry"], marker.get("event", "pressed")))
            marker_offsets = []
            for run, (begin, end) in zip(results, bounds):
                marker_offsets.append({
                    (event["entry"], event["action"]): event["vblank"] - begin
                    for event in run.get("input_events", ())
                    if (event["entry"], event["action"]) in wanted and begin <= event["vblank"] <= end
                })
            keys = set().union(*marker_offsets)
            if any(any(key not in markers for markers in marker_offsets) or
                   max(markers[key] for markers in marker_offsets) - min(markers[key] for markers in marker_offsets) >
                   scene.get("marker_vblank_tolerance", 2) for key in keys):
                measurement["comparison_issue"] = "The measured input marker offsets differ across runs"
                continue
            # Prevent a run that skipped much of the scene from comparing
            # favourably to another with samples covering its boundaries.
            omissions = [(r["first_sample_vblank"] - r["begin_vblank"],
                          r["end_vblank_exclusive"] - r["last_sample_vblank"] - 1)
                         for r in regions]
            boundary_tolerance = scene.get("sample_boundary_tolerance", 4)
            if any(max(values) - min(values) > boundary_tolerance for values in zip(*omissions)):
                measurement["comparison_issue"] = "The measured sample coverage differs near the scene boundaries"
                continue
            a, b = stats["A"]["medians"], stats["B"]["medians"]
            measurement["candidate_minus_baseline"] = {metric: b[metric] - a[metric] for metric in METRICS}
            measurement["change_percent"] = {
                metric: (b[metric] - a[metric]) / a[metric] * 100 if a[metric] else None
                for metric in METRICS
            }
    return matrix


def verify_patch_gain(matrix, minimum_gain_percent=2.0):
    """Conservative acceptance gate; ranges must not overlap for improved metric."""
    for scene, measurement in matrix.items():
        deltas = measurement.get("candidate_minus_baseline")
        require(deltas is not None, f"No matched baseline/candidate samples for {scene}")
        a, b = measurement["arms"]["A"], measurement["arms"]["B"]
        require(a["count"] >= 3 and b["count"] >= 3, f"Need three measured runs per build for {scene}")
        percent = measurement["change_percent"]
        require(percent["real_fps"] is not None and percent["real_fps"] >= 0,
                f"Candidate regressed new-frame FPS in {scene}")
        require(deltas["real_gap_p95_ms"] <= 0 and deltas["real_gap_p99_ms"] <= 0,
                f"Candidate regressed p95 or p99 frame pacing in {scene}")
        fps_gain = percent["real_fps"] is not None and percent["real_fps"] >= minimum_gain_percent and (
            b["min"]["real_fps"] > a["max"]["real_fps"])
        gap_gain = any(percent[metric] is not None and percent[metric] <= -minimum_gain_percent and
                       b["max"][metric] < a["min"][metric]
                       for metric in ("real_gap_p95_ms", "real_gap_p99_ms"))
        require(fps_gain or gap_gain, f"Candidate gain in {scene} does not exceed threshold and observed variation")


def verify_vulkan_gain(matrix):
    for scene, measurement in matrix.items():
        deltas = measurement.get("vulkan_minus_opengl")
        require(deltas is not None, f"No matched native OpenGL and Vulkan samples for {scene}")
        require(deltas["real_fps"] > 0, f"Vulkan did not improve new-frame FPS in {scene}")
        require(deltas["real_gap_p95_ms"] <= 0 and deltas["real_gap_p99_ms"] <= 0,
                f"Vulkan regressed p95 or p99 frame pacing in {scene}")


def benchmark_environment(directory, args, route, renderer, campaign):
    """Return the benchmark-specific environment, excluding inherited SOTC/PS2X overrides."""
    memcards, states = directory / "memcards", directory / "states"
    env = {key: value for key, value in os.environ.items() if not key.startswith(("SOTC_", "PS2X_"))}
    env.update(
        SOTC_GRAPHICS_API=renderer, SOTC_NATIVE="1", SOTC_NATIVE_GL="1",
        SOTC_BENCHMARK_TRACE=str(directory / "presentation.csv"),
        SOTC_BENCHMARK_STOP_VBLANK=str(route["stop_vblank"]),
        PS2X_STATS="1",
        PS2X_GS_THREADS="2", PS2X_AUDIO_PULL="1", PS2X_AUDIO_STREAM_GUEST_CLOCK="1",
        PS2X_MEMCARD_DIR=str(memcards), PS2X_STATE_DIR=str(states),
        PS2X_INPUT_CLOCK="frames", PS2X_INPUT_SCRIPT=";".join(route["input"]),
    )
    if args.window == "hidden":
        env.update(PS2X_HIDDEN_WINDOW="1", PS2X_BACKGROUND_WINDOW="1")
    if campaign == "SCES-53326":
        env.update(SOTC_NATIVE="0", PS2X_NATIVE_IOP_BOOT="0", PS2X_GS_HW="1")
        del env["PS2X_AUDIO_PULL"], env["PS2X_AUDIO_STREAM_GUEST_CLOCK"]
        if args.pal_renderer == "native":
            env.update(SOTC_PAL_NATIVE_PREVIEW="play", PS2X_GS_NODRAW="1")
        if platform.system() == "Linux":
            env["PS2X_VU1_NATIVE"] = "0"
    if renderer == "vulkan" and not args.launcher_selection:
        env["SOTC_VULKAN_DIAGNOSTIC"] = "direct"
    if renderer == "vulkan" and args.render_worker:
        env["SOTC_VULKAN_RENDER_WORKER"] = "1"
    if renderer == "vulkan" and args.alpha_profile:
        env["SOTC_VULKAN_ALPHA_PROFILE"] = "1"
    if renderer == "vulkan" and args.alpha_pair:
        env["SOTC_VULKAN_ALPHA_PAIR"] = "1"
    if renderer == "vulkan" and args.alpha_groups:
        env["SOTC_VULKAN_ALPHA_GROUPS"] = "1"
    if renderer == "vulkan" and args.paced_vulkan:
        env["SOTC_VULKAN_PACING"] = "1"
    if renderer == "vulkan" and args.texture_set_cache:
        env["SOTC_VULKAN_TEXTURE_SET_CACHE"] = "1"
    if renderer == "vulkan":
        for option, (variable, _, _) in VULKAN_EXPERIMENTS.items():
            if getattr(args, option):
                env[variable] = "1"
        if args.vulkan_pacing_trace:
            env["SOTC_VULKAN_PACING_TRACE"] = "1"
    if args.profile:
        env.update(SOTC_FRAME_LOG="1", SOTC_FRAME_LOG_ALL="1")
    if args.frame_profile:
        env["SOTC_FRAME_TRACE"] = "1"
    if args.gpu_profile and renderer == "opengl":
        env["SOTC_GL_GPU_PROFILE"] = "1"
    if args.cpu_skinning:
        env["SOTC_GPU_SKIN"] = "0"
    if args.toolchain_bin:
        env["PATH"] = str(args.toolchain_bin) + os.pathsep + env.get("PATH", "")
    return env


def run_game(directory, args, route, renderer, campaign, settings, *, game=None):
    game = game or args.game
    directory.mkdir()
    memcards = directory / "memcards"
    memcards.mkdir()
    (directory / "states").mkdir()
    # Each measured/warmup run starts with the exact same source card; the game
    # can save inside its own isolated directory without affecting later arms.
    shutil.copyfile(args.memcard, memcards / "Mcd001.ps2")
    (directory / "celosia_settings.cfg").write_text("\n".join(settings) + "\n", encoding="ascii")
    env = benchmark_environment(directory, args, route, renderer, campaign)
    print(f"{directory.name} {renderer} {campaign} ({game.name})", flush=True)
    with (directory / "last-game.log").open("wb") as log:
        process = subprocess.run([str(game), str(args.boot)], cwd=directory, env=env,
                                 stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout,
                                 creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
    require(process.returncode == 0,
            f"Game exited with 0x{process.returncode & 0xffffffff:08x}; see {directory / 'last-game.log'}")
    result = summarize_run(directory, route, renderer, args.gpu, campaign, hidden=args.window == "hidden")
    log = (directory / "last-game.log").read_text(encoding="utf-8", errors="replace")
    if args.frame_profile:
        result["frame_trace_records"] = log.count("[frame-trace]")
        if not result["frame_trace_records"]:
            print(f"Warning: structured frame trace unavailable in {directory}", flush=True)
    if args.gpu_profile and renderer == "opengl":
        result["gl_timer_status"] = dict(re.findall(r"^\[gl-timer\] context=(\w+) status=(\w+)", log, re.M))
        result["gl_timer_samples"] = len(re.findall(r"^\[gl-timer\].*\bgpuNs=\d+", log, re.M))
        if not result["gl_timer_samples"]:
            print(f"Warning: no OpenGL GPU timing results in {directory}", flush=True)
    # Verify loaded values on instrumented builds; older baseline builds may
    # not report this marker. It does not certify driver/window state.
    expected = dict(item.split("=", 1) for item in settings)
    expected["hidden"] = str(int(args.window == "hidden"))
    observed = re.findall(r"^\[benchmark-settings\] (.+)$", log, re.M)
    result["settings_observed"] = None
    if observed:
        values = dict(item.split("=", 1) for item in observed[-1].split() if "=" in item)
        for key in ("render_scale", "fxaa", "upscale_fsr", "cap30", "vsync", "fullscreen",
                    "hidden", "frame_generation", "window_resolution"):
            require(key in values and float(values[key]) == float(expected[key]),
                    f"Requested {key}={expected[key]} but observed {values.get(key)} in {directory}")
        result["settings_observed"] = values
    if campaign == "SCES-53326" and args.pal_renderer == "native":
        require(any(region["native_real_presentations"] for region in result["regions"].values()),
                f"No native PAL pictures in measured scenes in {directory}")
    if renderer == "vulkan" and args.alpha_pair:
        require(result["vulkan_alpha_pair"], f"Vulkan alpha phase pairing did not activate in {directory}")
    if renderer == "vulkan" and args.alpha_groups:
        require(result["vulkan_alpha_groups"], f"Vulkan disjoint alpha groups did not activate in {directory}")
    if renderer == "vulkan" and args.paced_vulkan:
        require(result["vulkan_present_pacing"] and result["vulkan_present_modes"] == ["immediate"],
                f"Vulkan immediate-mode pacing did not activate in {directory}")
    if renderer == "vulkan" and args.texture_set_cache:
        require(result["vulkan_texture_set_cache"], f"Vulkan persistent texture descriptors did not activate in {directory}")
    if renderer == "vulkan":
        for option in VULKAN_EXPERIMENTS:
            if getattr(args, option):
                require(option in result["vulkan_experiments"], f"{option} did not activate in {directory}")
        if args.vulkan_pacing_trace:
            require((directory / "vulkan-pacing.csv").is_file(), f"Pacing trace missing in {directory}")
        if args.vulkan_present_stages:
            require((directory / "vulkan-present-stages.csv").is_file(), f"Presentation stage trace missing in {directory}")
        if args.vulkan_geometry_timestamps:
            require("[vulkan-gpu] frame=" in (directory / "last-game.log").read_text(encoding="utf-8", errors="replace"),
                    f"GPU timestamp results missing in {directory}")
    if renderer == "vulkan" and args.render_worker:
        require("[graphics] Vulkan desktop render worker enabled" in
                (directory / "last-game.log").read_text(encoding="utf-8", errors="replace"),
                f"Vulkan render worker did not activate in {directory}")
    write_json(directory / "result.json", result)
    return result


def benchmark_settings(args):
    # Preset is loaded first: subsequent tuning overrides must not be reset by it.
    return ("quality_preset=1", "campaign_language=2",
            f"fullscreen={int(args.window == 'fullscreen')}", "screen=0", "window_resolution=4",
            f"vsync={int(args.vsync)}", "frame_generation=0", f"upscale_fsr={int(args.fsr)}",
            f"fxaa={int(args.fxaa)}", f"cap30={int(args.cap30)}", "volume=0",
            "texture_filter=1", f"render_scale={args.render_scale}")


def validate_route(route, campaign, card_digest):
    require(route.get("campaign", campaign) == campaign, f"The route does not target {campaign}")
    require(isinstance(route.get("stop_vblank"), int) and route["stop_vblank"] > 0,
            "The route must define a positive integer guest stop VBlank")
    require(isinstance(route.get("input"), list) and route["input"] and
            isinstance(route.get("regions"), list) and route["regions"],
            "The route must define scripted input and measured scenes")
    allowed_buttons = {"UP", "DOWN", "LEFT", "RIGHT", "CROSS", "CIRCLE", "SQUARE", "TRIANGLE",
                       "L1", "L2", "R1", "R2", "START", "SELECT", "WAIT", "LS_UP", "LS_DOWN",
                       "LS_LEFT", "LS_RIGHT", "LOOK_LEFT", "LOOK_RIGHT"}
    for entry in route["input"]:
        # Input parser skips unknown button names, which would shift marker
        # indexes; SNAP adds readbacks and cannot appear in a timing route.
        fields = entry.split(":") if isinstance(entry, str) else []
        require(2 <= len(fields) <= 4 and ";" not in entry and fields[1] in allowed_buttons,
                f"Unsupported input entry (including SNAP): {entry!r}")
        require(re.fullmatch(r"(?:\d+v?|\d+\.\d+|\+\d+v(?:@\d+)?|@3d|@[0-9a-fA-F]+(?:=[0-9a-fA-F]+)?)", fields[0]),
                f"Invalid scripted start time: {entry!r}")
        if len(fields) >= 3:
            require(not fields[2] or re.fullmatch(r"(?:\d+v?|\d+\.\d+)", fields[2]),
                    f"Invalid scripted duration: {entry!r}")
        if len(fields) == 4:
            require(re.fullmatch(r"r[1-9]\d*", fields[3]), f"Invalid scripted repeat: {entry!r}")
    for key in ("required_pressed", "required_released"):
        require(all(isinstance(index, int) and 0 <= index < len(route["input"])
                    for index in route.get(key, ())), f"Invalid input marker indexes in {key}")
    if "memcard_sha256" in route:
        expected_digest = route["memcard_sha256"]
        require(isinstance(expected_digest, str) and re.fullmatch(r"[a-fA-F0-9]{64}", expected_digest),
                "Invalid checkpoint memory card SHA-256")
        require(expected_digest.casefold() == card_digest, "Memory card does not match checkpoint route hash")
    require(all(scene.get("minimum_presentations", 100) >= 2 for scene in route["regions"]),
            "A measured scene needs at least two real presentations")
    require(len({scene["name"] for scene in route["regions"]}) == len(route["regions"]),
            "Scene names must be unique")
    for scene in route["regions"]:
        for key in ("begin", "end"):
            bound = scene[key]
            if isinstance(bound, int):
                require(0 <= bound <= route["stop_vblank"], f"Invalid scene boundary {bound}")
            else:
                require(isinstance(bound, dict) and isinstance(bound.get("entry"), int) and
                        0 <= bound["entry"] < len(route["input"]) and
                        bound.get("event", "pressed") in ("pressed", "released") and
                        isinstance(bound.get("offset", 0), int), f"Invalid input marker anchor: {bound}")
        if isinstance(scene["begin"], int) and isinstance(scene["end"], int):
            require(scene["begin"] < scene["end"], f"Scene {scene['name']} has reversed boundaries")
        require(scene.get("picture_scope", "any") in ("native", "gs", "mixed", "any"),
                f"Invalid picture_scope for scene {scene['name']}")
        for key in ("vblank_span_tolerance", "sample_boundary_tolerance", "start_vblank_tolerance",
                    "marker_vblank_tolerance"):
            require(isinstance(scene.get(key, 0), int) and scene.get(key, 0) >= 0,
                    f"Invalid {key} for scene {scene['name']}")
        require(0 <= scene.get("native_fraction_tolerance", 0.05) <= 1,
                f"Invalid native_fraction_tolerance for scene {scene['name']}")
        for marker in scene.get("match_markers", ()):
            require(isinstance(marker, dict) and isinstance(marker.get("entry"), int) and
                    0 <= marker["entry"] < len(route["input"]) and
                    marker.get("event", "pressed") in ("pressed", "released"),
                    f"Invalid match_markers entry for scene {scene['name']}")
    require(isinstance(route.get("stop_vblank_tolerance", 4), int) and route.get("stop_vblank_tolerance", 4) >= 0,
            "Invalid stop_vblank_tolerance")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("game", "boot", "memcard", "route", "out"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--candidate-game", type=Path,
                        help="Compare candidate B against --game A using the same renderer")
    parser.add_argument("--renderer", choices=("opengl", "vulkan"),
                        help="API for both builds in patch mode (default opengl)")
    parser.add_argument("--baseline-commit", help="Caller-supplied build A commit identifier")
    parser.add_argument("--candidate-commit", help="Caller-supplied build B commit identifier")
    parser.add_argument("--baseline-compiler", help="Caller-supplied compiler/version/flags for build A")
    parser.add_argument("--candidate-compiler", help="Caller-supplied compiler/version/flags for build B")
    parser.add_argument("--host-note", help="Record driver, power/cooling, or other test conditions")
    parser.add_argument("--toolchain-bin", type=Path)
    parser.add_argument("--gpu", required=True, help="Common substring of the GPU names in both backend logs")
    parser.add_argument("--sequence", help="A/B run order; default ABBA for API or ABBAAB for patch mode")
    parser.add_argument("--scene", action="append", help="Measure only this named scene. Can be repeated.")
    parser.add_argument("--render-scale", default="1", choices=("0.5", "0.75", "1", "1.25", "1.5", "2", "2.5", "3", "4"))
    parser.add_argument("--window", choices=("hidden", "windowed", "fullscreen"), default="hidden")
    parser.add_argument("--vsync", action="store_true")
    parser.add_argument("--fsr", action="store_true", help="Enable FSR output upscaling (OpenGL)")
    parser.add_argument("--fxaa", action="store_true", help="Enable FXAA (OpenGL)")
    parser.add_argument("--cap30", action="store_true", help="Enable 30 FPS limiter (OpenGL)")
    parser.add_argument("--pal-renderer", choices=("gs", "native"), default="gs",
                        help="PAL OpenGL presentation mode (ignored for USA)")
    parser.add_argument("--warmup", action=argparse.BooleanOptionalAction, default=None,
                        help="Warm each arm once before measuring (default on for patch mode, off for API mode)")
    parser.add_argument("--profile", action="store_true", help="Log per-frame timings; run this separately from performance comparisons")
    parser.add_argument("--frame-profile", action="store_true", help="Enable structured CPU/frame trace on supported builds")
    parser.add_argument("--gpu-profile", action="store_true", help="Enable OpenGL GPU timer diagnostics on supported builds")
    parser.add_argument("--cpu-skinning", action="store_true", help="Keep animated vertex transforms on the CPU for diagnosis")
    parser.add_argument("--launcher-selection", action="store_true", help="Request Vulkan through the normal launcher selection without a diagnostic override")
    parser.add_argument("--render-worker", action="store_true", help="Enable the experimental Vulkan desktop worker")
    parser.add_argument("--alpha-profile", action="store_true", help="Log Vulkan alpha-depth submission and fence diagnostics")
    parser.add_argument("--alpha-pair", action="store_true", help="Use experimental pairing of Vulkan alpha-depth draws")
    parser.add_argument("--alpha-groups", action="store_true", help="Group disjoint rigid triangles in Vulkan alpha-depth draws")
    parser.add_argument("--paced-vulkan", action="store_true", help="Use the experimental Vulkan presentation thread in immediate mode")
    parser.add_argument("--texture-set-cache", action="store_true", help="Reuse Vulkan texture descriptors between frames")
    for option, (_, _, help_text) in VULKAN_EXPERIMENTS.items():
        parser.add_argument("--" + option.replace("_", "-"), action="store_true", help=help_text)
    parser.add_argument("--vulkan-pacing-trace", action="store_true", help="Record the Vulkan pacing stages for diagnosis")
    parser.add_argument("--require-vulkan-gain", action="store_true", help="Fail unless Vulkan improves FPS and maintains p95/p99 for every measured scene")
    parser.add_argument("--require-patch-gain", action="store_true",
                        help="Require matched builds, no FPS/p95/p99 regression, and improvement exceeding observed variation")
    parser.add_argument("--minimum-gain-percent", type=float, default=2.0,
                        help="Minimum measurable FPS or p95/p99 gain for --require-patch-gain")
    parser.add_argument("--cooldown", type=float, default=15, help="Seconds between runs")
    parser.add_argument("--timeout", type=float, default=380, help="Seconds allowed per run")
    args = parser.parse_args()
    try:
        patch = args.candidate_game is not None
        require(patch or args.renderer is None, "--renderer requires --candidate-game")
        args.sequence = args.sequence or ("ABBAAB" if patch else "ABBA")
        args.warmup = patch if args.warmup is None else args.warmup
        arm_renderers = {label: args.renderer or "opengl" for label in RENDERERS} if patch else RENDERERS
        require(re.fullmatch(r"[AB]+", args.sequence), "--sequence accepts only A and B")
        require(not args.require_patch_gain or patch, "--require-patch-gain requires --candidate-game")
        require(not args.require_vulkan_gain or not patch, "--require-vulkan-gain requires API comparison mode")
        require(math.isfinite(args.minimum_gain_percent) and args.minimum_gain_percent > 0,
                "Minimum gain percent must be positive and finite")
        has_vulkan = any(arm_renderers[label] == "vulkan" for label in args.sequence)
        require(not args.gpu_profile or any(arm_renderers[label] == "opengl" for label in args.sequence),
                "OpenGL GPU profiling requires an OpenGL arm")
        if has_vulkan:
            require(not (args.fsr or args.fxaa or args.cap30),
                    "Direct Vulkan does not support FSR, FXAA or cap30; benchmark these on OpenGL only")
        else:
            require(not (args.render_worker or args.launcher_selection or args.alpha_profile or args.alpha_pair or
                         args.alpha_groups or args.paced_vulkan or args.texture_set_cache or args.vulkan_pacing_trace or
                         any(getattr(args, option) for option in VULKAN_EXPERIMENTS)),
                    "Vulkan options require a Vulkan arm")
        require(not args.alpha_groups or args.alpha_pair, "--alpha-groups requires --alpha-pair")
        require(not args.paced_vulkan or args.render_worker, "--paced-vulkan requires --render-worker")
        require(not args.vulkan_worker_queue or args.render_worker, "--vulkan-worker-queue requires --render-worker")
        require(not args.vulkan_worker_priority or args.render_worker, "--vulkan-worker-priority requires --render-worker")
        require(not args.vulkan_draw_transfer or args.render_worker, "--vulkan-draw-transfer requires --render-worker")
        require(not args.vulkan_pacing_trace or args.paced_vulkan, "--vulkan-pacing-trace requires --paced-vulkan")
        require(not args.vulkan_pacing_recover or args.paced_vulkan, "--vulkan-pacing-recover requires --paced-vulkan")
        profiling = (args.profile or args.frame_profile or args.gpu_profile or args.alpha_profile or args.vulkan_pacing_trace or
                     args.vulkan_production_profile or args.vulkan_draw_prep_profile or
                     args.vulkan_geometry_timestamps or args.vulkan_present_stages or args.vulkan_cpu_cycles)
        if args.require_vulkan_gain:
            require(args.sequence.count("A") >= 2 and args.sequence.count("B") >= 2 and not profiling,
                    "The Vulkan gain check requires two runs per renderer without profiling")
        if args.require_patch_gain:
            require(args.sequence.count("A") >= 3 and args.sequence.count("B") >= 3 and not profiling,
                    "The patch gain check requires three runs per build without profiling")
        require(args.gpu.strip(), "--gpu must name the intended adapter")
        require(math.isfinite(args.timeout) and args.timeout > 0 and math.isfinite(args.cooldown) and
                args.cooldown >= 0, "Invalid cooldown or timeout")
        for name in ("game", "boot", "memcard", "route"):
            setattr(args, name, getattr(args, name).resolve(strict=True))
        if patch:
            args.candidate_game = args.candidate_game.resolve(strict=True)
        if args.toolchain_bin:
            args.toolchain_bin = args.toolchain_bin.resolve(strict=True)
        campaign = CAMPAIGNS.get(args.boot.name.upper())
        require(campaign, "Expected the imported SCUS_974.72 or SCES_533.26 boot file")
        require(campaign != "SCES-53326" or not has_vulkan, "PAL Vulkan comparison is not supported")
        route = json.loads(args.route.read_text(encoding="utf-8"))
        card_sha256 = digest(args.memcard)
        validate_route(route, campaign, card_sha256)
        if args.scene:
            route["regions"] = [scene for scene in route["regions"] if scene["name"] in args.scene]
            require({scene["name"] for scene in route["regions"]} == set(args.scene), "Unknown --scene name")
        settings = benchmark_settings(args)
        arm_games = {"A": args.game, "B": args.candidate_game if patch else args.game}
        arm_metadata = {
            label: {"game": str(game), "game_sha256": digest(game), "renderer": arm_renderers[label],
                    "declared_commit": args.candidate_commit if patch and label == "B" else args.baseline_commit,
                    "declared_compiler": args.candidate_compiler if patch and label == "B" else args.baseline_compiler}
            for label, game in arm_games.items()
        }
        args.out = args.out.resolve()
        args.out.mkdir(parents=True)
        metadata = {
            "mode": "patch" if patch else "api",
            "arms": arm_metadata,
            "game": str(args.game), "game_sha256": arm_metadata["A"]["game_sha256"], "boot": str(args.boot),
            "boot_sha256": digest(args.boot), "memcard_sha256": card_sha256,
            "host": {"platform": platform.platform(), "machine": platform.machine(), "processor": platform.processor(),
                     "logical_cpu_count": os.cpu_count(), "notes": args.host_note},
            "campaign": campaign, "route": route, "route_sha256": digest(args.route),
            "sequence": args.sequence, "settings": settings, "gpu_expected": args.gpu,
            "hidden": args.window == "hidden", "window": args.window, "warmup": args.warmup,
            "cooldown_seconds": args.cooldown, "timeout_seconds": args.timeout,
            "pal_renderer": args.pal_renderer,
            "profile": args.profile, "frame_profile": args.frame_profile, "gpu_profile": args.gpu_profile,
            "cpu_skinning": args.cpu_skinning,
            "launcher_selection": args.launcher_selection,
            "render_worker": args.render_worker,
            "alpha_profile": args.alpha_profile,
            "alpha_pair": args.alpha_pair,
            "alpha_groups": args.alpha_groups,
            "paced_vulkan": args.paced_vulkan,
            "texture_set_cache": args.texture_set_cache,
            "vulkan_experiments": [option for option in VULKAN_EXPERIMENTS if getattr(args, option)],
            "vulkan_pacing_trace": args.vulkan_pacing_trace,
            "require_vulkan_gain": args.require_vulkan_gain,
            "require_patch_gain": args.require_patch_gain,
            "minimum_gain_percent": args.minimum_gain_percent,
        }
        write_json(args.out / "inputs.json", metadata)
        def execute(label, directory):
            require(digest(arm_games[label]) == arm_metadata[label]["game_sha256"],
                    f"Executable for arm {label} changed during the matrix")
            require(digest(args.boot) == metadata["boot_sha256"], "Boot executable changed during the matrix")
            require(digest(args.memcard) == card_sha256, "Source memory card changed during the matrix")
            result = run_game(directory, args, route, arm_renderers[label], campaign, settings, game=arm_games[label])
            result.update(arm=label, game_sha256=arm_metadata[label]["game_sha256"])
            write_json(directory / "result.json", result)
            return result

        if args.warmup:
            for label in dict.fromkeys(args.sequence):
                execute(label, args.out / f"warmup-{label}")
                time.sleep(args.cooldown)
        results = []
        for index, label in enumerate(args.sequence, 1):
            if index > 1:
                time.sleep(args.cooldown)
            directory = args.out / f"{index:02d}-{label}"
            result = execute(label, directory)
            results.append({"directory": directory.name, **result})
        matrix = patch_matrix_metrics(results, route) if patch else matrix_metrics(results, route)
        write_json(args.out / "summary.json", {"inputs": metadata, "runs": results, "scenes": matrix})
        print(json.dumps(matrix, indent=2))
        if args.require_vulkan_gain:
            verify_vulkan_gain(matrix)
        if args.require_patch_gain:
            verify_patch_gain(matrix, args.minimum_gain_percent)
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"Benchmark failed: {error}\n")


if __name__ == "__main__":
    main()
