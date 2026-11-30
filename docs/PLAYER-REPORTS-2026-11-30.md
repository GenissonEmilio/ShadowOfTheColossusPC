# Desktop player reports — 2026-11-30

## Baseline and limits

The remote default branch and latest release were both `3a71dc9` / v1.2.17
when checked on November 30. Work is isolated on `codex/player-reports-20261130`.
The Android branch and phone are outside this investigation. The initial audit
below preceded release preparation; the follow-up records subsequent checks.
Windows graphics tests use hidden windows; the save fixture opens
no window and uses synthetic VM state and private files.

Sources: [general problems #1](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/1),
[low FPS #23](https://github.com/GenissonEmilio/ShadowOfTheColossusPC/issues/23),
their comments and attached logs, and the authenticated RecompLauncher developer
report list. Player logs are private investigation inputs, not redistributed here.

## Confirmed defects and changes

| Area | Defect | Change and coverage |
| --- | --- | --- |
| Previous frame | A newly allocated or resized OpenGL target was sampled before it contained a previous frame. This can feed undefined pixels and old letterbox contents into temporal effects. | Track history readiness, skip feedback until the first complete frame, and use the current scene for a requested previous-frame copy when history is absent. Successful state restoration marks its uploaded history ready. |
| Intermediate effects | Replaying a mesh prefix omits preceding composites. Windows also lacked the desktop chronology guard used on Linux. | On desktop, preserve live chronological composition when several capture layers or preceding effects prevent a correct mesh-only replay. Leave the Vita/Android replay policy intact. |
| USA campaign selection | A shared `campaign_language` choice could be ignored after a JSON campaign preference had been stored. RecompLauncher exposed only the F1 interface language. | Honor the shared USA choice, save it atomically to one CFG, and expose a separate USA campaign selector in RecompLauncher. Preserve old JSON selections as fallback, per-edition PAL choices, memory cards, and separate localized quick states. |
| Hybrid GPU request | Any existing REG_SZ preference was treated as an explicit GPU selection, including values containing only unrelated fields. Source Windows builds also depended on a CI-only GLFW option. | Preserve every existing field and explicit GPU mode; append high performance only if no GPU preference exists. Default GLFW's driver exports on in Windows CMake; retain an explicit OFF override. Tests mock the registry. |
| FPS after F8 | Restoring the replay frame index could report thousands of new frames that were never simulated. | Count process-lifetime VIF1 submissions for FPS while retaining the restored timeline for scripts and native state. A regression loads frame 32132 after frame 284 and checks that only the next actual submission increments FPS activity. |
| F5 pause | The EE assembled a complete machine payload, then decoded/copied it again for validation before handing it to the writer. | Capture and validate subsystem chunks on the EE, then assemble the identical archive in the existing writer. Only captured data crosses threads; pre-write validation, CRCs, identity checks, rollback, and atomic replacement remain. |

The graphical fixtures reproduce defects in the baseline. They do not establish
that every reported bar glitch, ending effect, or colossus artifact has the same
cause. The language log in report 168282 explicitly says `campaignLanguage=pt-BR`;
it does not show the user's attempted selection or a missing translation.

## RecompLauncher triage

| Report / reported version | Symptom | Evidence and disposition |
| --- | --- | --- |
| 168282 / 1.2.17 | Bars, Portuguese campaign despite changing language, FPS drops; finished the game | RTX 5070 Ti is active. The new selector addresses the campaign/interface distinction and ignored shared choice. GL fixtures cover temporal allocation and composition errors. Full-scene retesting remains necessary. |
| 166477 / 1.2.4 | Draw distance, shadows and stutter | RTX 2060 SUPER log also has new-frame drops while host/game counters remain near 60. Test current geometry and presentation separately; an old report is not proof that 1.2.17 fixed it. |
| 165767 / 1.2.15 | Low FPS, possible hardware limit | Ryzen 3 3200G / RX 580. Specifications alone do not establish a hardware limit or GPU-selection defect. Same-scene current-version timings required. |
| 165300 / 1.2.15 | DualSense reconnect, squished UI, render freezes while audio/input continue | The attached file is a launcher log. The confirmed DS4 Linux repair is a different device/path. No freeze or DualSense resolution is claimed. |
| 164656 / 1.2.15 | Stutter | Ryzen 5 4600G / RTX 3050. The prior release already moved file writes off the EE; this change also removes save-payload assembly/decoding from its pause. General playback stutter remains a separate investigation. |
| 160734 / 1.2.9 | Cutscene freeze and stutter | Ryzen 5 4600H / integrated Radeon / 7 GB. Later audio, save and VU1 changes exist; no reporter-specific confirmation yet. |
| 158819 / 1.2.6 | Graphics faults and cutscenes below 30 FPS | Ryzen 7 5700G / integrated Radeon. Later render/timing changes require retest; do not classify as fixed from release notes alone. |
| 158024 / 1.2.6 | Below 10 FPS | i5-13420H / RTX 3050. Verify the actual OpenGL renderer and current scene timings; both GPUs support multiple possible bottlenecks. |
| 155698 / 1.2.4 | Requests Vulkan for performance | A backend request is not proof of an OpenGL defect. No Vulkan backend is introduced by this patch. |
| 153138 / 1.2.3 | Repeated startup/intro crash | Ryzen 9 3900X / RX 7800 XT. Previously asked to retest 1.2.9; current reproduction and game/crash log remain necessary. |

The recent general-issues comments confirm earlier HUD, controller, Gaius and
ghost-tail fixes. Pelagia's crown, transient Agro corruption, Phalanx slowdown
and ending graphics still require scene-level comparison. They are not silently
closed by these changes.

## FPS evidence

All four original Windows logs from issue #23 identify **Radeon RX 560X** as the
OpenGL renderer. The 14.8–28.3 game-frame rates with roughly 100 host FPS do not
support the proposed explanation that the dedicated GPU was simply absent.
The later Intel HD 3000 Linux logs are a different machine and do not confirm
that the original Windows case is fixed.

In report 168282, 131 of 966 five-second windows have game/host FPS at least 58
but fewer than 55 new frames per second. At 3465 s, real FPS is 41.8, with 18.2
repeated frames/s while game and host remain near 60. CPU averages and zero
readback/upload samples do not isolate short GPU stalls or publication timing.

A hidden RTX 2060 shared-context probe deliberately placed every third producer
submission 0.5 ms after its corresponding host poll. Across 180 polls per run,
the existing optional wait recovered imminent frames: no-wait runs repeated
42/40 frames, wait runs 3/0. This artificial workload does not include gameplay,
swap timing or a saturated GPU. An earlier real-game RTX 2060 A/B favored no-wait.
The Windows default is therefore unchanged. A controlled comparison of
`SOTC_NATIVE_SHARED_WAIT=0` and `1` on the reporter's same scene is still required.

## Validation

- F5 pause A/B: three alternating pairs, identical Clang Release fixture and
  50,550,229-byte synthetic machine payload, replacing only the runtime object
  with the baseline or candidate state coordinator. First-save median
  `captureMs + validateMs` was 284.65 ms before and 207.75 ms after (27.0%
  lower). All six runs passed the 119 checks. Archive assembly and disk writes
  occur asynchronously and are excluded from this pause measure. These are
  synthetic save timings, not a gameplay FPS benchmark.
- Clean Windows Release runtime build: LLVM-MinGW, SSE4.1, two build workers,
  FFmpeg disabled. This validates compilation/linking, not FMV playback.
- OpenGL on RTX 2060 in hidden contexts: the baseline fails four new pixel
  checks. The patch passes 4,197 checks in each shared wait/no-wait mode, 94
  CPU/GS-bloom checks, 94 CPU/legacy-bloom checks and 95 rejected-shared-context
  fallback checks. Includes texture leases, resize, history restore, current
  letterbox placement and composition before blur.
- Windows synthetic full-runtime fixture: 119 checks, including full state
  roundtrip, malformed captures, truncated/CRC-invalid files, executable/card
  identity, partial-restore rollback, locked-file replacement failure and
  waiting for an in-flight write during shutdown. The Windows workflow runs
  this target when building a fresh compiler kit.
- Windows driver exports, explicit CMake OFF option, hidden OpenGL 3.3 context,
  per-thread CPU fixture and Unicode atomic state-file fixture passed.
- 27 compatible Python checks passed: six campaign-language tests, three
  RecompLauncher setup/play tests and eighteen graphics/settings/GPU tests.
  The unrestricted Linux-suite run on Windows was not green: it includes
  Linux-only fcntl/ioctl, colon-containing sysfs fixtures, POSIX permissions
  and symlink operations unavailable in this Windows environment. These
  failures are recorded rather than presented as a successful Linux run.

No end-to-end campaign run, PAL performance result, full freeze reproduction,
or FPS increase on the reporters' machines is claimed by this validation.

## Follow-up before v1.2.18

The complete GCC 16.2.0-7 / FFmpeg 9.1-1 Windows runtime, generated USA game,
video and controller tools compile and link. Runtime/GS checks now total 127.
The new first-capture test verifies window polling can return while a worker is
blocked, without changing synchronous capture behavior. Controller setup #60
now opens an automatic live preview for mapped devices, preserves custom
profiles and follows English/Portuguese/Spanish launcher language, with English
as the Japanese fallback. Unicode profile replacement and mapping precedence
pass the Windows fixture. Desktop input also checks one-time database loading.

The filter-cache graphics fixture passes 4,216 checks in each shared
wait/no-wait mode, 113 CPU/GS-bloom checks, 113 legacy-bloom checks and 114
rejected-shared-context fallback checks. These include invalidation and animated
user-shader behavior, not just comparison against the implementation.

Hidden Windows game runs used RTX 2060, 1280×720 (960×720 fitted picture),
FSR/FXAA, a 30 FPS cap and no frame generation. The first 145-second pair gave
an opening median of 28.68 real FPS on v1.2.17 and 20.41 on the candidate.
A 45-second pair in the reverse order gave 26.03 on the candidate and 16.43
on v1.2.17. Both versions exhibit long host stalls. These wall-clock windows
also cover different guest-frame ranges, so the medians do not establish a
causal regression or improvement.

Within the same candidate binary, cache-off/on and reverse-order comparisons
did not establish a stable benefit. With stall tracing enabled, completed
blocks of at least 100 ms occurred in `flush-swap-poll`, not `filters`, `read`
or `release`. That final stage includes multiple calls; it does not identify
which call or driver mechanism is responsible. GPU samples in one reverse
pair showed 50–54 °C and low power states, not thermal saturation.

Consequently the cache is opt-in on Windows (`SOTC_PRESENT_CACHE=1`), while
Linux retains its default with an explicit `0` override. The extra shared-frame
buffer remains opt-in everywhere it is available. No percentage of campaign
FPS improvement is advertised. Player-specific stalls and visual reports
remain open pending same-scene retesting.
