# Performance telemetry and repeatable A/B tests

This is the first diagnostic step of the performance work (PERF-001, 002, 003).
It is not a change intended to improve FPS by itself. Use the measurements
to decide whether an individual bottleneck is on the guest/recording thread,
the render worker, the graphics driver/GPU, or presentation.

## Read the counters correctly

`realFps` is the rate of new displayed pictures. `gameFps` counts VIF1
submissions (a proxy for game production); `hostFps` includes repeated and
generated pictures. The guest VBlank clock is a separate timeline.
For a 30 FPS source, the target period is 33.3 ms; for 60 FPS it is 16.7 ms.
A stable host at 60 Hz alone does not show that either goal is met.

On Windows and Linux (including Android where supported), `[load]` now reports
OS-accounted thread CPU time. A slot without two valid samples of the same
registration has `n/a`, rather than being interpreted as 100% busy. CPU time
is divided by elapsed host wall time per sampling window: this is the share
of **one logical CPU**, not the whole system. Sleeping, blocking, driver wait
and descheduling can all reduce that share. A slot represents a registered
worker, not a sum of all audio/IOP/driver threads; not every runtime has
every worker. Other platforms report that the CPU clock is unavailable.

The legacy `tl` values are wall-clock intervals from VIF submission through
VU1 completion, GS FINISH and the next submission. They are not exclusive
costs of particular threads, especially for the native USA path.
Shared texture wait, worker wall time and host wall time may overlap.
Do not sum them to estimate frame duration.

## Opt-in diagnostics

For example, from a prepared Linux profile:

```bash
PS2X_STATS=1 SOTC_FRAME_TRACE=1 SOTC_GL_GPU_PROFILE=1 \
  ShadowOfTheColossusPC --play --data-dir /path/to/profile
```

Set the same environment variables before launching on Windows from
PowerShell (`$env:SOTC_FRAME_TRACE = "1"`, etc.). Diagnose using
`last-game.log`. Turn the detailed profiling variables **off** for measured
A/B throughput runs; logging and queries can change scheduling and GPU load.

- `SOTC_FRAME_TRACE=1`: structured `[frame-trace]` wall/CPU duration events.
  `idKind` separates host and renderer counters; `id` identifies the work in
  that context, `vblank` is the observed guest clock, and `revision` identifies
  an image when available. VBlank may jump across save/load. A revision of
  zero means it was not known at the measurement point, not frame zero.
  `wallUs` and `cpuUs` are different clocks; CPU may be unavailable.
- `SOTC_GL_GPU_PROFILE=1`: context-local OpenGL elapsed-time queries. Look for
  `[gl-timer]` output; `gpuNs` is elapsed GPU nanoseconds for the named pass.
  Results are polled only when available, in subsequent frames, using a
  bounded query pool; a saturated pool drops measurements rather than
  forcing a wait. Unsupported timer query capability leaves the render path
  unmodified. GLES disjoint timer samples are considered invalid and discarded.
- `SOTC_FRAME_LOG=1 SOTC_FRAME_LOG_ALL=1`: existing detailed frame counters,
  usable independently of the new trace flags.
- `PS2X_PAL_PROFILE=1` and `PS2X_GS_HW_STATS=1`: existing PAL/GS profiling
  options, for the compatibility renderer rather than the USA native path.

Do not use GPU samples to infer exclusive CPU time. Geometry may include
skinned and alpha/depth draws within a larger measured pass; GPU time from
nested work is not another independent interval. An absent pass/sample is
not evidence of zero cost. GPU queries in flight at shutdown are not
synchronously drained just to complete a trace.

For independent stage statistics (p50/p95/p99/max in milliseconds):

```bash
python3 tools/performance_trace_summary.py /path/to/last-game.log -o /tmp/stages.json
```

The summary separates wall, CPU and GPU by context and stage. It records
reported drops, capability status, and skips unavailable CPU readings. It deliberately does not
add samples across clocks or contexts. Compare individual stage distributions
only on matched, representative parts of a scene; a dropped sample is not a
zero-duration sample.

## Patch A/B on the same renderer

Use two independently prepared game executables built from the same imported
disc edition. Keep disc data, GPU, settings, driver, display and card fixed.
From this checkout:

```bash
python3 tools/desktop_render_benchmark.py \
  --game /path/to/reference/game \
  --candidate-game /path/to/candidate/game \
  --boot /path/to/disc/SCUS_974.72 \
  --memcard /path/to/reference/Mcd001.ps2 \
  --route tools/benchmarks/usa-vulkan.json \
  --renderer opengl --gpu "RX 560X" \
  --baseline-commit REFERENCE_SHA --candidate-commit CANDIDATE_SHA \
  --baseline-compiler "Clang -O1" --candidate-compiler "Clang -O1" \
  --host-note "driver, CPU, display refresh, power and temperature conditions" \
  --window hidden --render-scale 1 --sequence ABBAAB --warmup \
  --out /path/to/new-results-directory
```

With `--candidate-game`, A/B means reference vs candidate builds using the
same renderer. Without it, A/B retains the original OpenGL/Vulkan meaning.
The tool copies the source card for each run and records executable and card
hashes, requested settings, observable active GPU/API, input markers,
guest VBlank spans, and presentation transitions. The existing scripted
sanctuary/corridor routes are appropriate as smoke scenarios; they cannot
stand in for all battles.

Use `--window windowed` or `--window fullscreen`, `--vsync`, `--cap30`,
`--fsr`, `--fxaa`, `--render-scale 0.5` / `1.25` / `2` to reproduce
specific reports. Keep the baseline and candidate settings identical. Flags
may not apply to all renderers; the harness rejects unsupported combinations.
Frame generation stays disabled. The new `--frame-profile` and
`--gpu-profile` options are diagnostic runs and should not be used to
declare a performance gain. `--require-patch-gain` rejects regressions
and gains smaller than the observed variation; it is not a confidence
interval. See the [route contract](../tools/benchmarks/README.md).

For a battle, prepare an authorized checkpoint on the original game's
memory card, not a build-specific save state. Supply a private card and a
custom route JSON containing the campaign identifier, expected guest rate,
stop VBlank, input script and required press/release marks with regions
anchored to those marks. Do not guess scene boundaries or input sequences
without validating them in the game first. Check that both runs reach the
same loaded scene; keep the route and card hash with the results. There are
no bundled new colossus battle routes or game files in this change.

Prefer at least three runs per arm, alternating with warmup and cooldown.
Report the median and run-to-run spread of real FPS and real-picture
p95/p99 gaps; do not call a tiny gain near the 60 FPS cap a win. Test
visual fidelity separately to avoid screenshot readback affecting results.
See [DESEMPENHO-DESKTOP.md](DESEMPENHO-DESKTOP.md) and
[VULKAN-BENCHMARK.md](VULKAN-BENCHMARK.md) for the previous hardware evidence.

## Tests without game data

```bash
bash tools/linux/test_performance_telemetry.sh
```

The synthetic fixtures check blocked, busy and absent thread handling;
bounded, nonblocking query collection, nested scopes and disjoint results;
and benchmark/trace parsing. They do not measure real GPU performance or
validate a game route. A full platform build, driver-backed execution and
matched gameplay runs with the original imported game are still required
before using these tools to approve a performance change.
