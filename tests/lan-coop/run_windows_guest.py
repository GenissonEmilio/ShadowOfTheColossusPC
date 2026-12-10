"""Run the private Windows Quadratus QA executable on an isolated Win32 desktop."""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import shutil
import subprocess


def require_isolated_desktop():
    expected = os.environ.get("SOTC_QA_DESKTOP", "")
    if not re.fullmatch(r"SotCQA-[0-9a-f]{10}", expected):
        raise RuntimeError("Start this worker with the isolated Win32 desktop runner")
    user = ctypes.WinDLL("user32", use_last_error=True)
    user.GetThreadDesktop.argtypes = (wintypes.DWORD,)
    user.GetThreadDesktop.restype = wintypes.HANDLE
    user.GetUserObjectInformationW.argtypes = (
        wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD, wintypes.LPVOID,
    )
    desktop = user.GetThreadDesktop(ctypes.windll.kernel32.GetCurrentThreadId())
    name = ctypes.create_unicode_buffer(256)
    if not user.GetUserObjectInformationW(desktop, 2, name, ctypes.sizeof(name), None):
        raise ctypes.WinError(ctypes.get_last_error())
    if name.value != expected:
        raise RuntimeError(f"Expected isolated desktop {expected!r}, found {name.value!r}")
    return name.value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--boot", type=Path, required=True, help="imported USA SCUS_974.72")
    parser.add_argument("--toolchain", type=Path, required=True, help="matching Windows kit toolchain/bin")
    parser.add_argument("--out", type=Path, required=True, help="a fresh disposable profile")
    parser.add_argument("--memcard", type=Path, help="copied USA QA memory card")
    parser.add_argument("--input", required=True, help="guest controller replay")
    parser.add_argument("--wander", choices=("trace", "1"), default="1")
    parser.add_argument("--camera", choices=("p1", "p2"), default="p1")
    parser.add_argument("--route", action="store_true", help="try the original Quadratus beach fixture")
    parser.add_argument("--waypoint", help="override the beach position as x,y,z for QA")
    parser.add_argument("--snapshot-seconds", type=int, default=2, help="seconds between screenshots, 0 for none")
    parser.add_argument("--vblanks", type=int, default=10500)
    parser.add_argument("--timeout", type=int, default=300)
    args = parser.parse_args()
    if args.waypoint and not args.route:
        parser.error("--waypoint requires --route")
    if args.snapshot_seconds < 0:
        parser.error("--snapshot-seconds must be nonnegative")
    desktop = require_isolated_desktop()
    game, boot, tc = (p.resolve(strict=True) for p in (args.game, args.boot, args.toolchain))
    with boot.open("rb") as source:
        if boot.name != "SCUS_974.72" or source.read(4) != b"\x7fELF":
            raise ValueError("Expected imported SCUS-97472 boot ELF")

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    for name in ("memcards", "states", "frames"):
        (out / name).mkdir()
    if args.memcard:
        shutil.copyfile(args.memcard.resolve(strict=True), out / "memcards/Mcd001.ps2")
    (out / "celosia_settings.cfg").write_text(
        "fullscreen=0\nrender_scale=1\nvolume=0\nvsync=0\n", encoding="ascii")
    env = {key: value for key, value in os.environ.items() if not key.upper().startswith(("SOTC_", "PS2X_"))}
    system = Path(os.environ["SystemRoot"])
    env.update(
        PATH=os.pathsep.join(map(str, (tc, system / "System32", system))),
        PS2X_HIDDEN_WINDOW="1", PS2X_BACKGROUND_WINDOW="1",
        PS2X_MEMCARD_DIR=str(out / "memcards"), PS2X_STATE_DIR=str(out / "states"),
        PS2X_INPUT_CLOCK="frames", PS2X_INPUT_SCRIPT=args.input,
        PS2X_NO_SPU2_AUDIO="1", PS2X_STATS="1",
        SOTC_GRAPHICS_API="opengl", SOTC_NATIVE="1", SOTC_NATIVE_GL="1",
        SOTC_QA_QUADRATUS="1", SOTC_LAN_WANDER=args.wander, SOTC_LAN_CAMERA=args.camera,
        SOTC_BENCHMARK_TRACE=str(out / "presentation.csv"),
        SOTC_BENCHMARK_STOP_VBLANK=str(args.vblanks),
    )
    if args.snapshot_seconds:
        env.update(PS2X_SNAPSHOT_DIR=str(out / "frames"),
                   PS2X_SNAPSHOT_SECONDS=str(args.snapshot_seconds))
    if args.route:
        env["SOTC_QA_QUADRATUS_ROUTE"] = "1"
    if args.waypoint:
        env["SOTC_QA_QUADRATUS_WAYPOINT"] = args.waypoint

    log = out / "game.log"
    with log.open("wb", buffering=0) as stream:
        completed = subprocess.run(
            [str(game), str(boot)], cwd=out, env=env, stdin=subprocess.DEVNULL,
            stdout=stream, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW,
            timeout=args.timeout,
        )
    report = {
        "exit": completed.returncode, "desktop": desktop, "log": str(log),
        "vblank_limit": args.vblanks, "frames": len(list((out / "frames").glob("frame_*.png"))),
    }
    (out / "result.json").write_text(json.dumps(report) + "\n", encoding="utf-8")
    raise SystemExit(completed.returncode)


if __name__ == "__main__":
    main()
