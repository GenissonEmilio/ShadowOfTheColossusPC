# Reproducible desktop benchmark routes

`tools/desktop_render_benchmark.py` runs prepared game executables with an
imported, user-supplied disc and a private copy of the same memory card per run.
It does not download or create game data. Use Python 3.11+.

## Compare a patch on the same API

Example with a route already checked into the repository:

```sh
python tools/desktop_render_benchmark.py \
  --game /path/to/baseline/game \
  --candidate-game /path/to/candidate/game \
  --renderer opengl \
  --boot /path/to/imported/disc/SCUS_974.72 \
  --memcard /path/to/Mcd001.ps2 \
  --route tools/benchmarks/usa-vulkan-corridor.json \
  --gpu 'RTX 2060' --out /path/to/new/result-directory \
  --baseline-commit BASE_SHA --candidate-commit CANDIDATE_SHA \
  --host-note 'same driver, power plan and cooling' \
  --require-patch-gain
```

A is the baseline and B is the candidate. Both builds must use the same
runtime-supported presentation trace and API. Patch mode defaults to
`ABBAAB` (three samples per build) and a separate warmup of each arm.
Use `--sequence BAABBA` to reverse the order, `--cooldown N` to set
inter-run rest, or `--no-warmup` for a controlled cold process start.
Warmups are saved but excluded from measured results. Each game gets a new
copy of the input card and an empty state directory; no live save or
save state from the other build is reused. The source card, executable and
boot hashes are checked before each run.

Without `--candidate-game`, the existing API comparison remains: A is
OpenGL, B is Vulkan, the default sequence is ABBA, warmup is opt-in, and
`--require-vulkan-gain` retains its existing role. The `--sequence A`
single OpenGL run is useful for a diagnostics-only pass.

Window and filter settings apply identically to both arms:
`--window hidden|windowed|fullscreen`, `--render-scale 0.5|1|1.25|2`
(and other supported scales), `--vsync`, `--cap30`, `--fsr`, and `--fxaa`.
Frame generation is disabled. Direct Vulkan does not currently support FSR,
FXAA or the 30 FPS cap; the harness rejects these combinations. PAL uses
OpenGL and GS by default; `--pal-renderer native` opts into the existing
PAL native play path; mark gameplay regions as native to reject fallback.
Choose a PAL 50/60 Hz route that matches the memory-card configuration.
When measuring visible/fullscreen, leave the benchmark window focused and
keep all physical gamepad/keyboard/mouse input neutral (the runtime's
scripted input can be combined with physical input).

A diagnostic run may use `--profile` (existing frame logs),
`--frame-profile` (new structured CPU/frame trace) or `--gpu-profile`
(new non-blocking OpenGL GPU timers). View results in each run's
`last-game.log`; unsupported or older builds report missing results rather
than fabricating samples. A gain gate cannot be combined with profiling.
The `inputs.json` records executable/card/boot/route hashes, declared
commit/compiler labels (caller-provided, not verified against a binary
build manifest), host notes, requested settings and arms. Where a runtime
has the new `[benchmark-settings]` log, loaded settings are verified.
Older builds report `settings_observed=null`; effective driver VSync,
actual output dimensions, shader activation and thermal conditions still
require inspection of the logs/profile and test environment.

## Create a route for a later checkpoint

The checked-in routes cover the opening, corridor, shrine and walking
workloads. There are no tested input sequences for the outdoor and
colossus 7/11/12 routes in this PR: those must be recorded and checked using
an actual user-owned game and a reproducible memory card. Do not guess
navigation inputs or commit saved games. Instead, copy a route JSON and
set these fields from a verified rehearsal:

| Field | Contract |
|---|---|
| `name` | Descriptive route name, e.g. the checkpoint and movement being measured |
| `campaign` | `SCUS-97472` (USA) or `SCES-53326` (PAL) |
| `memcard_sha256` | Optional but recommended SHA-256 of the exact checkpoint card; mismatch aborts |
| `expected_guest_hz` | Expected final guest video rate, from logs; last observed value must match |
| `stop_vblank` | Positive guest VBlank at which the runtime should stop, past all region ends |
| `stop_vblank_tolerance` | Optional maximum final trace shortfall (default 4 VBlanks); record why increased |
| `input` | Ordered script entries supported by the runtime (see below) |
| `required_pressed` / `required_released` | Zero-based indexes of script entries whose first press/release must be logged |
| `regions` | List of named measured intervals |

Use actual in-game progress saved on a memory card, then script the boot/menu
navigation to that save. The harness passes `PS2X_INPUT_CLOCK=frames` and
`PS2X_INPUT_SCRIPT`; it does not inject an incompatible quick state.
Input entry syntax is the runtime's `START:BUTTON:DURATION[:rN]`:
absolute guest VBlank `<n>v`, relative guest VBlank `+<n>v` or
`+<n>v@<earlier-entry-index>`, guest RAM anchor `@<address>=<hex-value>`,
and `@3d` loading anchor. Duration can be in VBlanks with a `v` suffix.
Use only validated anchors for the selected game edition. A `WAIT` entry
is a no-button anchor. An optional `rN` field repeats a press at N-VBlank
intervals as supported by the runtime. `SNAP` is deliberately rejected
because it adds screenshot/readback work to a timed path.

Each region has unique `name`, `begin`, `end` (exclusive) and optional
`minimum_presentations` (default 100, at least 2). A boundary is either a
guest VBlank integer or an input event object
`{"entry": <index>, "event": "pressed"|"released", "offset": <integer>}`,
where `event` defaults to `pressed` and `offset` to zero. Offsets are
relative to the observed guest VBlank of the event. Set `picture_scope`
to `native`, `gs` or `mixed` to require that type of image; `any` (default)
does not force a scope. Optional `match_markers` contains input-event
objects (without offsets) that must occur inside the measured scene.

Patch summaries compare spans (default `vblank_span_tolerance=2`),
sample coverage (`sample_boundary_tolerance=4`), required input marker
offsets within scenes (`marker_vblank_tolerance=2`), native/GS scope and
native fraction (`native_fraction_tolerance=0.05`). For a route whose
absolute beginning is required to match, set `start_vblank_tolerance`.
Anchored loading-relative scenes can legitimately start at different
absolute VBlanks. Inspect the region bounds, marker offsets and a separate
visual/reference pass before treating them as identical game scenes.

## Read the results

Each run contains raw log, `presentation.csv`, requested settings and
`result.json`. `summary.json` separates measured arms, medians/ranges,
deltas, frame-time percentiles, repeated/generated counts and gaps over
50/100 ms. Non-matching scenes are labelled with `comparison_issue`, not
presented as valid gains. Same-API comparisons require the same logged GPU
identifier and guest rate history. The trace captures presented images,
not a guarantee of visual/physics correctness.

The optional patch gain gate requires three samples per build, no median
FPS/p95/p99 regression and at least one median FPS/p95/p99 improvement
above the configured threshold (default 2%) whose sample ranges do not
overlap. This is deliberately conservative and is **not** a statistical
confidence interval. A failed or inconclusive gate does not prove the
patch is bad. File evidence and run distributions remain available even
if the gate fails. Inspect individual worst cases and whole-campaign,
memory, audio, and fidelity tests separately. Do not claim FPS improvements
from synthetic unit tests or untested checkpoints.
