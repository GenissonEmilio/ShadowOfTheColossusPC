#!/usr/bin/env python3
"""Run a matched hidden-window gameplay benchmark with a prepared desktop game."""

import argparse
import csv
import hashlib
import json
import math
import os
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
           "real_gap_p50_ms", "real_gap_p95_ms", "real_gap_p99_ms", "real_gap_max_ms")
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
    "vulkan_alpha_shared_edges": ("SOTC_VULKAN_ALPHA_SHARED_EDGES", "[vulkan] FB_ONLY shared edge groups enabled",
                                  "Group expanded alpha strip pairs with provably disjoint coverage"),
    "vulkan_draw_transfer": ("SOTC_VULKAN_DRAW_TRANSFER", "[graphics] Vulkan draw ownership transfer enabled",
                              "Transfer the completed draw list to the desktop Vulkan backend"),
    "vulkan_worker_priority": ("SOTC_VULKAN_WORKER_PRIORITY", "[graphics] Vulkan worker above-normal priority enabled",
                                "Test above-normal priority for the Windows Vulkan render worker"),
    "vulkan_cpu_cycles": ("SOTC_VULKAN_CPU_CYCLES", "[vulkan] Windows render thread cycle profile enabled",
                           "Measure scheduled CPU cycles in the Windows render worker"),
    "vulkan_defer_texture_release": ("SOTC_VULKAN_DEFER_TEXTURE_RELEASE", "[vulkan] bounded deferred texture release enabled",
                                    "Spread texture destruction over frames after Vulkan has retired their GPU use"),
    "vulkan_retain_command_storage": ("SOTC_VULKAN_RETAIN_COMMAND_STORAGE", "[vulkan] non-transient geometry command pool enabled",
                                     "Use a non-transient geometry command pool on Windows"),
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
                require(monotonic and row["host"] == last["host"] + 1,
                        f"Missing or non-monotonic presentation in {path}:{number}")
            else:
                require(row["host"] == 1, f"Trace must start at the first presentation in {path}")
            rows.append(row)
            last = row
    require(len(rows) > 1, f"Insufficient presentations in {path}")
    return rows


def read_events(log, required):
    events = {}
    for entry, action, frame, vblank in INPUT_EVENT.findall(log):
        events.setdefault((int(entry), action), {"frame": int(frame), "vblank": int(vblank)})
    missing = [entry for entry in required if (entry, "pressed") not in events]
    require(not missing, f"Required input markers did not execute: {missing}")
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


def summarize_run(run, route, renderer, gpu, campaign):
    log = (run / "last-game.log").read_text(encoding="utf-8", errors="replace")
    marker = "[sotc] PAL GAMECORE entered" if campaign == "SCES-53326" else "[sotc] GAMECORE entered"
    require(marker in log and "[run] exiting loop" in log, f"GAMECORE or clean shutdown marker missing in {run}")
    graphics = re.findall(r"^\[graphics\] active=(\S+)(.*)$", log, re.M)
    if renderer == "vulkan":
        require(any(api == renderer and {"mode=direct", "hidden=1"} <= set(info.split()) for api, info in graphics),
                f"Hidden direct Vulkan presentation did not activate in {run}")
        require(not any(api == "opengl" for api, _ in graphics) and "Vulkan direct output failed" not in log,
                f"Direct Vulkan presentation fell back during {run}")
    else:
        require(any(api == renderer for api, _ in graphics) and not any(api == "vulkan" for api, _ in graphics),
                f"OpenGL presentation did not activate in {run}")
    device = (VK_DEVICE if renderer == "vulkan" else GL_DEVICE).search(log)
    require(device and gpu.casefold() in device[1].casefold(), f"Requested GPU {gpu!r} missing in {run}")
    rate = re.findall(r"\bguestHz=([0-9.]+)", log)
    expected_rate = route.get("expected_guest_hz")
    if rate and expected_rate is not None:
        require(float(rate[-1]) == expected_rate, f"Expected guest rate {expected_rate} Hz, got {rate[-1]} in {run}")
    require("[benchmark]" not in log, f"Runtime reported a benchmark trace failure in {run}")
    events = read_events(log, route.get("required_pressed", ()))
    rows = read_trace(run / "presentation.csv", renderer)
    require(rows[-1]["generated"] == 0, f"Unexpected generated frames in {run}")
    regions = {}
    for scene in route["regions"]:
        begin = resolve(scene["begin"], events)
        end = resolve(scene["end"], events)
        required = scene.get("minimum_presentations", 100)
        regions[scene["name"]] = region_metrics(rows, begin, end, required)
    return {
        "renderer": renderer,
        "gpu": device[1].strip(),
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


def verify_vulkan_gain(matrix):
    for scene, measurement in matrix.items():
        deltas = measurement.get("vulkan_minus_opengl")
        require(deltas is not None, f"No matched native OpenGL and Vulkan samples for {scene}")
        require(deltas["real_fps"] > 0, f"Vulkan did not improve new-frame FPS in {scene}")
        require(deltas["real_gap_p95_ms"] <= 0 and deltas["real_gap_p99_ms"] <= 0,
                f"Vulkan regressed p95 or p99 frame pacing in {scene}")


def run_game(directory, args, route, renderer, campaign, settings):
    directory.mkdir()
    memcards = directory / "memcards"
    memcards.mkdir()
    states = directory / "states"
    states.mkdir()
    shutil.copyfile(args.memcard, memcards / "Mcd001.ps2")
    (directory / "celosia_settings.cfg").write_text("\n".join(settings) + "\n", encoding="ascii")
    env = {key: value for key, value in os.environ.items() if not key.startswith(("SOTC_", "PS2X_"))}
    env.update(
        SOTC_GRAPHICS_API=renderer, SOTC_NATIVE="1", SOTC_NATIVE_GL="1",
        SOTC_BENCHMARK_TRACE=str(directory / "presentation.csv"),
        SOTC_BENCHMARK_STOP_VBLANK=str(route["stop_vblank"]),
        PS2X_STATS="1", PS2X_HIDDEN_WINDOW="1", PS2X_BACKGROUND_WINDOW="1",
        PS2X_GS_THREADS="2", PS2X_AUDIO_PULL="1", PS2X_AUDIO_STREAM_GUEST_CLOCK="1",
        PS2X_MEMCARD_DIR=str(memcards), PS2X_STATE_DIR=str(states),
        PS2X_INPUT_CLOCK="frames", PS2X_INPUT_SCRIPT=";".join(route["input"]),
    )
    if campaign == "SCES-53326":
        env.update(SOTC_NATIVE="0", PS2X_NATIVE_IOP_BOOT="0", PS2X_GS_HW="1")
        del env["PS2X_AUDIO_PULL"], env["PS2X_AUDIO_STREAM_GUEST_CLOCK"]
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
    if args.cpu_skinning:
        env["SOTC_GPU_SKIN"] = "0"
    if args.toolchain_bin:
        env["PATH"] = str(args.toolchain_bin) + os.pathsep + env.get("PATH", "")
    print(f"{directory.name} {renderer} {campaign}", flush=True)
    with (directory / "last-game.log").open("wb") as log:
        process = subprocess.run([str(args.game), str(args.boot)], cwd=directory, env=env,
                                 stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout,
                                 creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
    require(process.returncode == 0,
            f"Game exited with 0x{process.returncode & 0xffffffff:08x}; see {directory / 'last-game.log'}")
    result = summarize_run(directory, route, renderer, args.gpu, campaign)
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("game", "boot", "memcard", "route", "out"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--toolchain-bin", type=Path)
    parser.add_argument("--gpu", required=True, help="Common substring of the GPU names in both backend logs")
    parser.add_argument("--sequence", default="ABBA", help="A is OpenGL, B is direct Vulkan")
    parser.add_argument("--scene", action="append", help="Measure only this named scene. Can be repeated.")
    parser.add_argument("--render-scale", default="1", choices=("0.5", "1", "2", "3", "4"))
    parser.add_argument("--warmup", action="store_true", help="Run each selected renderer once before the matrix")
    parser.add_argument("--profile", action="store_true", help="Log per-frame timings; run this separately from performance comparisons")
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
    parser.add_argument("--cooldown", type=float, default=15, help="Seconds between runs")
    parser.add_argument("--timeout", type=float, default=380, help="Seconds allowed per run")
    args = parser.parse_args()
    try:
        require(re.fullmatch(r"[AB]+", args.sequence), "--sequence accepts only A and B")
        require(not args.alpha_groups or args.alpha_pair, "--alpha-groups requires --alpha-pair")
        require(not args.paced_vulkan or args.render_worker, "--paced-vulkan requires --render-worker")
        require(not args.vulkan_worker_queue or args.render_worker, "--vulkan-worker-queue requires --render-worker")
        require(not args.vulkan_worker_priority or args.render_worker, "--vulkan-worker-priority requires --render-worker")
        require(not args.vulkan_draw_transfer or args.render_worker, "--vulkan-draw-transfer requires --render-worker")
        require(not args.vulkan_pacing_trace or args.paced_vulkan, "--vulkan-pacing-trace requires --paced-vulkan")
        require(not args.vulkan_pacing_recover or args.paced_vulkan, "--vulkan-pacing-recover requires --paced-vulkan")
        if args.require_vulkan_gain:
            require(args.sequence.count("A") >= 2 and args.sequence.count("B") >= 2 and
                    not (args.profile or args.alpha_profile or args.vulkan_pacing_trace or args.vulkan_production_profile or
                         args.vulkan_draw_prep_profile or args.vulkan_geometry_timestamps or args.vulkan_present_stages or
                         args.vulkan_cpu_cycles),
                    "The Vulkan gain check requires two runs per renderer without profiling")
        require(args.gpu.strip(), "--gpu must name the intended adapter")
        require(math.isfinite(args.timeout) and args.timeout > 0 and math.isfinite(args.cooldown) and
                args.cooldown >= 0, "Invalid cooldown or timeout")
        for name in ("game", "boot", "memcard", "route"):
            setattr(args, name, getattr(args, name).resolve(strict=True))
        if args.toolchain_bin:
            args.toolchain_bin = args.toolchain_bin.resolve(strict=True)
        campaign = CAMPAIGNS.get(args.boot.name.upper())
        require(campaign, "Expected the imported SCUS_974.72 or SCES_533.26 boot file")
        route = json.loads(args.route.read_text(encoding="utf-8"))
        require(route.get("campaign", campaign) == campaign, f"The route does not target {campaign}")
        require(route["input"] and route["regions"] and int(route["stop_vblank"]) > 0,
                "The route must define a guest stop VBlank, scripted input and measured scenes")
        require(all(scene.get("minimum_presentations", 100) >= 2 for scene in route["regions"]),
                "A measured scene needs at least two real presentations")
        require(len({scene["name"] for scene in route["regions"]}) == len(route["regions"]),
                "Scene names must be unique")
        if args.scene:
            route["regions"] = [scene for scene in route["regions"] if scene["name"] in args.scene]
            require({scene["name"] for scene in route["regions"]} == set(args.scene), "Unknown --scene name")
        settings = ("fullscreen=0", "screen=0", "window_resolution=4", "vsync=0", "frame_generation=0",
                    "upscale_fsr=0", "fxaa=0", "cap30=0", "volume=0", "quality_preset=1",
                    "texture_filter=1", f"render_scale={args.render_scale}")
        args.out = args.out.resolve()
        args.out.mkdir(parents=True)
        metadata = {
            "game": str(args.game), "game_sha256": digest(args.game), "boot": str(args.boot),
            "boot_sha256": digest(args.boot), "memcard_sha256": digest(args.memcard),
            "campaign": campaign, "route": route, "route_sha256": digest(args.route),
            "sequence": args.sequence, "settings": settings, "gpu_expected": args.gpu,
            "hidden": True, "warmup": args.warmup,
            "profile": args.profile, "cpu_skinning": args.cpu_skinning,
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
        }
        write_json(args.out / "inputs.json", metadata)
        if args.warmup:
            for label in dict.fromkeys(args.sequence):
                run_game(args.out / f"warmup-{label}", args, route, RENDERERS[label], campaign, settings)
                time.sleep(args.cooldown)
        results = []
        for index, label in enumerate(args.sequence, 1):
            if index > 1:
                time.sleep(args.cooldown)
            directory = args.out / f"{index:02d}-{label}"
            result = run_game(directory, args, route, RENDERERS[label], campaign, settings)
            results.append({"directory": directory.name, **result})
        matrix = matrix_metrics(results, route)
        write_json(args.out / "summary.json", {"inputs": metadata, "runs": results, "scenes": matrix})
        print(json.dumps(matrix, indent=2))
        if args.require_vulkan_gain:
            verify_vulkan_gain(matrix)
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"Benchmark failed: {error}\n")


if __name__ == "__main__":
    main()
