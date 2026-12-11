from pathlib import Path
import os
import re
import subprocess
import shutil
import sys


def checkpoint_startup(script):
    buttons = {"START": 0x0008, "DOWN": 0x0040, "CROSS": 0x4000}
    intervals = []
    for entry in script.split(";"):
        match = re.fullmatch(r"([0-9]{1,9})v:([A-Z]+):([0-9]{1,9})v", entry)
        if not match or match[2] not in buttons or int(match[3]) == 0:
            raise SystemExit(f"Unsupported QA checkpoint startup entry {entry!r}; "
                             "expected <vblank>v:<START|DOWN|CROSS>:<duration>v")
        start, duration = int(match[1]), int(match[3])
        intervals.append(f"{start} {start + duration} {buttons[match[2]]}")
    return "\n".join(intervals)


qa = Path(__file__).resolve().parent / "combat-runs"
qa.mkdir(exist_ok=True)
name = sys.argv[1]
checkpoint = os.environ.get("SOTC_QA_LIVE_CHECKPOINT") == "1" and bool(os.environ.get("SOTC_QA_LIVE"))
if checkpoint and (Path(name).name != name or name in ("", ".", "..")):
    raise SystemExit("QA checkpoints need a new profile under combat-runs")
profile = qa / name
profile.mkdir(mode=0o700)
kit = Path(os.environ.get("SOTC_QA_COMPILER", qa.parent / "combat-kit/ShadowOfTheColossusPC/compiler")).resolve()
boot = Path(os.environ["SOTC_QA_BOOT"]).expanduser().resolve()
audio_sink = os.environ.get("SOTC_QA_AUDIO_SINK")
if audio_sink:
    sink_list = subprocess.check_output(["pactl", "list", "short", "sinks"], text=True)
    if not audio_sink.startswith("sotc_qa_bacia_") or audio_sink not in {
        line.split()[1] for line in sink_list.splitlines() if line.strip()
    }:
        raise SystemExit("QA audio needs an isolated PulseAudio sink")
(profile / "celosia_settings.cfg").write_text(
    f"fullscreen=0\nscreen=3\nwindow_resolution=4\nvolume={8 if audio_sink else 0}\nvsync=0\n")
env = {k: v for k, v in os.environ.items() if not k.startswith(("SOTC_", "PS2X_"))}
env.update(LD_LIBRARY_PATH=str(kit / "lib"), PS2X_HIDDEN_WINDOW="1", PS2X_BACKGROUND_WINDOW="1",
           PS2X_MEMCARD_DIR=str(profile / "memcards"), PS2X_STATE_DIR=str(profile / "savestates"),
           PS2X_SNAPSHOT_DIR=str(profile), PS2X_SNAPSHOT_FRAMES="700", PS2X_NO_SPU2_AUDIO="1",
           PS2X_EXIT_AT_FRAME="3150", SDL_AUDIODRIVER="dummy", DRI_PRIME="0", SOTC_NATIVE="1",
           SOTC_NATIVE_GL="1", PS2X_STATS="1",
           SOTC_TRACE_CALLS="0x13673a0,0x115eea0,0x1360508,0x139ce50,0x1451640,0x1349a98,0x1376840,0x13494d8",
           SOTC_FREE_ROAM_BOSS="3", PS2X_INPUT_SCRIPT=(
               "800v:START:12v;950v:CROSS:12v;1030v:START:12v;1100v:CROSS:12v;"
               "1250v:CROSS:12v;1430v:START:12v;1530v:CROSS:12v;1770v:START:12v;"
               "1900v:CROSS:12v;2130v:START:12v;2250v:CROSS:12v;"
               "2520v:LS_DOWN:50v;2575v:LS_RIGHT:30v;2820v:LS_UP:92v"))
if audio_sink:
    env.pop("PS2X_NO_SPU2_AUDIO")
    env["PULSE_SINK"] = audio_sink
if sys.argv[1] == "campaign-control":
    env.pop("SOTC_FREE_ROAM_BOSS")
    env["PS2X_EXIT_AT_FRAME"] = "2500"
else:
    env["SOTC_PRIVATE_TEMPLE_PROBE"] = "1"
    if len(sys.argv) > 2:
        env["SOTC_PRIVATE_GARBAGE_EXTRA"] = sys.argv[2]
    if sys.argv[1].startswith("fresh-redistribute"):
        env["SOTC_PRIVATE_REDISTRIBUTE"] = "1"
    if sys.argv[1].startswith("fresh-redistribute-focused"):
        env["SOTC_PRIVATE_REDISTRIBUTE_FOCUSED"] = {"v2": "2", "v3": "3", "placed": "2", "visible": "2", "collision": "2", "v4": "4"}.get(sys.argv[1].rsplit("-", 1)[-1], "1")
        env["PS2X_SNAPSHOT_FRAMES"] = "300"
    if sys.argv[1].startswith("fresh-wait"):
        env["SOTC_PRIVATE_WAIT_FOR_ROOM"] = "1"
        env["PS2X_EXIT_AT_FRAME"] = "5600"
    else:
        env["PS2X_EXIT_AT_FRAME"] = "2900"
    if sys.argv[1] == "temple-early":
        env["SOTC_PRIVATE_EARLY_TEMPLE"] = "1"
        env["PS2X_EXIT_AT_FRAME"] = "2850"
if sys.argv[1].startswith("spare-"):
    env["SOTC_PRIVATE_SPARE_HEAP"] = "1"
    env["SOTC_PRIVATE_REDISTRIBUTE"] = "1"
    env["SOTC_PRIVATE_REDISTRIBUTE_FOCUSED"] = "2"
    if sys.argv[1].startswith("spare-placed"):
        env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_EXIT_AT_FRAME"] = "3200"
if sys.argv[1].startswith("spare-placed-origin"):
    env["SOTC_PRIVATE_SHIFT_STAGE_ORIGIN"] = "1"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "46"
    env["PS2X_DUMP_RAM_PATH"] = str(profile / "test-ram.bin")
    env["PS2X_SNAPSHOT_FRAMES"] = "120"
    env["PS2X_EXIT_AT_FRAME"] = "3850"
if "-bare" in sys.argv[1]:
    env["SOTC_PRIVATE_BARE_POOL"] = "1"
    env.pop("SOTC_PRIVATE_REDISTRIBUTE", None)
if "-courtyard" in sys.argv[1]:
    env["SOTC_PRIVATE_SHRINE_ANCHOR"] = "-338,1.06,-259"
    env["SOTC_PRIVATE_EXERCISE"] = "1"
    if sys.argv[1].endswith("-group"):
        env["SOTC_PRIVATE_USE_SHRINE_GROUND"] = "1"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "58"
    env["PS2X_EXIT_AT_FRAME"] = "4600"
    env["PS2X_INPUT_SCRIPT"] = (
        env["PS2X_INPUT_SCRIPT"].split(";2520v:")[0] +
        ";2520v:LS_LEFT:175v;2740v:L1:600v;3290v:LS_UP:70v;3720v:LS_LEFT:60v")
if "-doorway" in sys.argv[1]:
    env["SOTC_PRIVATE_SHRINE_ANCHOR"] = "-291,-1.83,-236"
    env["SOTC_PRIVATE_DOORWAY_VIEW"] = "1"
    if sys.argv[1].endswith("-battle"):
        env["SOTC_PRIVATE_BOOT_BATTLE"] = "1"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "52"
    env["PS2X_EXIT_AT_FRAME"] = "4300"
    env["PS2X_SNAPSHOT_FRAMES"] = "90"
    env["PS2X_INPUT_SCRIPT"] = (
        env["PS2X_INPUT_SCRIPT"].split(";2520v:")[0] +
        ";2610v:L1:1200v;3640v:LS_LEFT:28v;3950v:LS_UP:48v")
if sys.argv[1] == "spare-placed-track":
    env["SOTC_PRIVATE_SHRINE_LWS"] = "1"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "46"
    env["PS2X_DUMP_RAM_PATH"] = str(profile / "test-ram.bin")
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_EXIT_AT_FRAME"] = "3550"
if sys.argv[1] == "fresh-skip-opening":
    env["SOTC_PRIVATE_SKIP_OPENING"] = "1"
    env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_EXIT_AT_FRAME"] = "3350"
if sys.argv[1] == "fresh-redistribute-focused-collision":
    env["SOTC_PRIVATE_NATIVE_COLLISION"] = "1"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_EXIT_AT_FRAME"] = "3200"
if sys.argv[1] == "fresh-redistribute-focused-v4":
    env["PS2X_SNAPSHOT_FRAMES"] = "120"
    env["PS2X_EXIT_AT_FRAME"] = "3200"
if sys.argv[1] == "fresh-redistribute-focused-placed":
    env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_EXIT_AT_FRAME"] = "3350"
if sys.argv[1] in ("fresh-redistribute-focused-v3", "fresh-redistribute-focused-visible"):
    env["SOTC_PRIVATE_MOVE_ACTOR"] = "1"
    env["SOTC_PRIVATE_EARLY_MOVE"] = "1"
    env["PS2X_SNAPSHOT_FRAMES"] = "90"
    env["PS2X_EXIT_AT_FRAME"] = "3500"
if sys.argv[1].startswith("qa-card"):
    fixture = Path(os.environ["SOTC_QA_CARD"]).expanduser().resolve()
    if not fixture.is_file(): raise SystemExit("QA card is missing")
    (profile/"memcards").mkdir()
    shutil.copyfile(fixture, profile/"memcards/Mcd001.ps2")
    env["PS2X_SNAPSHOT_FRAMES"] = "300"
    env["PS2X_EXIT_AT_FRAME"] = "6200"
    if sys.argv[1] == "qa-card-geometry":
        env["SOTC_PRIVATE_MOVE_ACTOR"] = "1"
    if sys.argv[1] == "qa-card-reposition":
        env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["PS2X_INPUT_SCRIPT"] = (
         "800v:START:12v;950v:DOWN:12v;1030v:CROSS:12v;1250v:CROSS:12v;"
        "1360v:CROSS:12v;1520v:CROSS:12v;3140v:START:12v;3280v:CROSS:12v;"
        "3500v:LS_DOWN:220v;3780v:L1:120v;4020v:LS_UP:95v;"
        "4800v:LS_DOWN:180v;5200v:L1:150v;5480v:LS_RIGHT:120v;5800v:LS_UP:90v")
if sys.argv[1].startswith("qa-card-late-doorway"):
    env["SOTC_PRIVATE_SPARE_HEAP"] = "1"
    env["SOTC_PRIVATE_REDISTRIBUTE"] = "1"
    env["SOTC_PRIVATE_REDISTRIBUTE_FOCUSED"] = "2"
    env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["SOTC_PRIVATE_SHIFT_STAGE_ORIGIN"] = "1"
    env["SOTC_PRIVATE_LATE_TEMPLE"] = "1"
    env["SOTC_PRIVATE_SHRINE_ANCHOR"] = "-291,-1.83,-236"
    env["SOTC_PRIVATE_DOORWAY_VIEW"] = "1"
    env["SOTC_PRIVATE_BOOT_BATTLE"] = "1"
    env["PS2X_EXIT_AT_FRAME"] = "7350"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "114"
    env["PS2X_DUMP_RAM_PATH"] = str(profile / "test-ram.bin")
    env["PS2X_INPUT_SCRIPT"] += ";5890v:L1:345v;6470v:LS_UP:49v;6860v:L1:140v"
    if sys.argv[1].endswith("-bare"):
        env.pop("SOTC_PRIVATE_REDISTRIBUTE", None)
    if sys.argv[1].endswith("-hybrid"):
        env["SOTC_PRIVATE_STREAM_TEXTURES"] = "1"
        env.pop("SOTC_PRIVATE_BOOT_BATTLE", None)
if sys.argv[1].startswith("qa-card-early-pool-"):
    env["SOTC_PRIVATE_SPARE_HEAP"] = "1"
    env["SOTC_PRIVATE_REPOSITION"] = "1"
    env["SOTC_PRIVATE_SHIFT_STAGE_ORIGIN"] = "1"
    env["SOTC_PRIVATE_SHRINE_ANCHOR"] = "-291,-1.83,-236"
    env["SOTC_PRIVATE_DOORWAY_VIEW"] = "1"
    env["SOTC_PRIVATE_DOORWAY_LATE_VIEW"] = "1"
    env["PS2X_EXIT_AT_FRAME"] = "6950"
    env["PS2X_SNAPSHOT_FRAMES"] = "100"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "104"
    env["PS2X_DUMP_RAM_PATH"] = str(profile / "test-ram.bin")
    env["PS2X_INPUT_SCRIPT"] += ";5880v:L1:400v;6400v:LS_UP:85v"
    if "-random-" in sys.argv[1]:
        env.pop("SOTC_PRIVATE_SHRINE_ANCHOR", None)
        env["SOTC_PRIVATE_SHRINE_RANDOM_SEED"] = "0" if sys.argv[1].endswith("-a") else "1"
if sys.argv[1] == "valus-stage-baseline":
    env["SOTC_FREE_ROAM_BOSS"] = "1"
    env["SOTC_PRIVATE_VALUS_BASELINE"] = "1"
    env["SOTC_TRACE_CALLS"] += ",0x13a4ad0"
    env["SOTC_PRIVATE_SPARE_HEAP"] = "1"
    env["PS2X_EXIT_AT_FRAME"] = "3350"
    env["PS2X_SNAPSHOT_FRAMES"] = "150"
    env["PS2X_DUMP_RAM_AT_SECONDS"] = "46"
    env["PS2X_DUMP_RAM_PATH"] = str(profile / "test-ram.bin")
env.pop("PS2X_DUMP_RAM_AT_SECONDS", None)
env.pop("PS2X_DUMP_RAM_PATH", None)
env["SOTC_BENCHMARK_STOP_VBLANK"] = "7000"
env["SOTC_GRAPHICS_API"] = "opengl"
env["vblank_mode"] = "0"
exe = "combat-usa"
if os.environ.get("SOTC_QA_BACIA_MESH"):
    exe = "bacia-usa"
    env["SOTC_QA_BACIA_MESH"] = os.environ["SOTC_QA_BACIA_MESH"]
    for option in ("SOTC_QA_BACIA_COLLISION", "SOTC_QA_BACIA_WALK", "SOTC_QA_BACIA_DUEL",
                   "SOTC_QA_BACIA_PRIORITY", "SOTC_QA_BACIA_ARENA", "SOTC_QA_BACIA_TEXTURE_CATALOG",
                   "SOTC_QA_BACIA_FLOOR_NTO", "SOTC_QA_BACIA_ROCK_NTO", "SOTC_QA_BACIA_WALL_NTO"):
        if os.environ.get(option):
            env[option] = os.environ[option]
if sys.argv[1].startswith(("qa-card-early-pool-doorway", "qa-card-campaign-recording")):
    env["PS2X_EXIT_AT_FRAME"] = "10800"
    env["SOTC_BENCHMARK_STOP_VBLANK"] = os.environ.get("SOTC_QA_STOP_VBLANK", "7850")
    env["PS2X_SNAPSHOT_FRAMES"] = "120"
    env["SOTC_PRIVATE_COMBAT_TELEMETRY"] = "1"
    env["SOTC_TRACE_CALLS"] += ",0x134a418,0x139d6b0,0x139d6f0,0x139d718,0x1377700,0x1377480,0x137c888,0x134a338,0x1085e40,0x13b63d0,0x13b6260,0x10cbf40,0x10cbf78,0x10cbf08,0x1352b30,0x1352b88"
    env["PS2X_INPUT_SCRIPT"] = env["PS2X_INPUT_SCRIPT"].split(";5880v:")[0]
    env["PS2X_INPUT_SCRIPT"] += os.environ.get("SOTC_QA_ROUTE", (
        ";5880v:L1:620v;6400v:LS_UP:260v;6480v:R1:720v;"
        "6545v:TRIANGLE:22v;6720v:LS_UP:290v;6865v:TRIANGLE:22v;"
        "7060v:SQUARE:80v;7200v:L1:400v"))
    if sys.argv[1].startswith("qa-card-campaign-recording"):
        env.pop("SOTC_FREE_ROAM_BOSS", None)
        env["SOTC_PRIVATE_CAMPAIGN_RECORDING"] = "1"
    if os.environ.get("SOTC_QA_NATIVE_HEAP_ONLY"):
        env.pop("SOTC_PRIVATE_SPARE_HEAP", None)
    env.update({key: value for key, value in os.environ.items() if key.startswith("SOTC_PRIVATE_")})
    if env.get("SOTC_PRIVATE_BACIA_SKIP_SHRINE"):
        env["PS2X_INPUT_SCRIPT"] = env["PS2X_INPUT_SCRIPT"].split(";3140v:")[0]
    if env.get("SOTC_QA_BACIA_ARENA") and env.get("SOTC_QA_BACIA_DUEL") and not env.get("SOTC_PRIVATE_BACIA_LEGACY_LOAD"):
        # Gaius's native stage and dependencies belong to area 24.
        env["SOTC_PRIVATE_BACIA_NATIVE_FIELD"] = "1"
        env.pop("SOTC_PRIVATE_SPARE_HEAP", None)
if os.environ.get("SOTC_QA_LIVE"):
    env["SOTC_QA_LIVE_PAD"] = str(profile / "live-pad.txt")
    if checkpoint:
        env["SOTC_QA_STARTUP_PAD"] = checkpoint_startup(env.pop("PS2X_INPUT_SCRIPT"))
        (profile / "savestates").mkdir(mode=0o700)
        env["SOTC_QA_LIVE_CHECKPOINT"] = "1"
    env["PS2X_EXIT_AT_FRAME"] = "0"
    env["SOTC_BENCHMARK_STOP_VBLANK"] = os.environ.get("SOTC_QA_STOP_VBLANK", "18000")
    env["PS2X_SNAPSHOT_FRAMES"] = "180"
    for option in ("SOTC_QA_KNIGHT_NODES", "SOTC_QA_LARGER_PARTITION"):
        if os.environ.get(option):
            env[option] = "1"
if os.environ.get("SOTC_QA_BACIA_DUEL") and os.environ.get("SOTC_QA_THREAD_DUMP"):
    env["PS2X_THREAD_DUMP"] = "3"
if trace := os.environ.get("SOTC_QA_TRACE_CALLS"):
    env["SOTC_TRACE_CALLS"] = trace
    env["SOTC_TRACE_EVERY"] = os.environ.get("SOTC_QA_TRACE_EVERY", "1000")
for option in ("SOTC_QA_GAIUS_IMPACT", "SOTC_QA_GAIUS_GRIP"):
    if os.environ.get(option):
        env[option] = "1"
with (profile / "game.log").open("w") as log:
    result = subprocess.run([str(qa.parent / exe), str(boot)], env=env, cwd=profile,
                            stdout=log, stderr=subprocess.STDOUT, timeout=340 if os.environ.get("SOTC_QA_LIVE") else 205)
print(f"{profile.name}: exit {result.returncode}", flush=True)
raise SystemExit(result.returncode)
