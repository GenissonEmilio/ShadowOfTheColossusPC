"""Send a finite pad command to an isolated Gaius QA process."""
import argparse
from pathlib import Path
import time

parser = argparse.ArgumentParser()
parser.add_argument("profile")
parser.add_argument("vblanks", type=int)
parser.add_argument("lx", type=float)
parser.add_argument("ly", type=float)
parser.add_argument("buttons", type=lambda s: int(s, 0))
parser.add_argument("--rx", type=float, default=0)
parser.add_argument("--ry", type=float, default=0)
args = parser.parse_args()
profile = Path(args.profile)
if profile.name != args.profile or not args.profile.startswith("qa-card-"):
    parser.error("expected the name of a local QA profile")
if not 0 <= args.vblanks <= 600 or not 0 <= args.buttons <= 65535:
    parser.error("vblanks or mask out of range")
if not all(-1 <= axis <= 1 for axis in (args.lx, args.ly, args.rx, args.ry)):
    parser.error("pad axes must be in [-1, 1]")
profile = Path(__file__).resolve().parent / "combat-runs" / profile
if not (profile / "game.log").is_file():
    parser.error("QA profile is missing")
command = profile / "live-pad.txt"
pending = command.with_suffix(".partial")
pending.write_text(f"{time.monotonic_ns()} {args.vblanks} {args.lx} {args.ly} {args.rx} {args.ry} {args.buttons:x}\n")
pending.replace(command)
