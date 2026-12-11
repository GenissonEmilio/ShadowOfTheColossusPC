"""Measure finite stick inputs in an isolated Bacia session."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import time

root = Path(__file__).resolve().parents[1]


position = re.compile(rb"\[combat-qa\] v=(\d+) wander=\(([^)]+)\)")
confirmed = re.compile(rb"\[bacia-arena\] active=1 .* vblank=(\d+)")


def wait_for(log, find, seconds):
    timeout = time.monotonic() + seconds
    while time.monotonic() < timeout:
        if log.is_file():
            result = find(log.read_bytes())
            if result is not None:
                return result
        time.sleep(0.16)
    raise TimeoutError(f"Missing sample in {log.name}")


def after_frame(log, earliest):
    def find(data):
        for match in reversed(list(position.finditer(data))):
            frame = int(match[1])
            if frame >= earliest:
                return frame, tuple(float(axis) for axis in match[2].split(b","))
        return None

    return wait_for(log, find, 15)


def run(profile):
    log = profile / "game.log"
    active = wait_for(log, confirmed.search, 175)
    frame, start = after_frame(log, int(active[1]) + 30)
    actions = [
        ("direita", 96, 1, 0), ("esquerda", 96, -1, 0),
        ("frente", 96, 0, -1), ("tras", 96, 0, 1),
        ("em_direcao_a_borda", 500, 0, -1), ("voltar_da_borda", 180, 0, 1),
        ("sair_de_lado", 160, 1, 0),
    ]
    for name, frames, x, y in actions:
        subprocess.run([sys.executable, "-B", str(root / "combat-pad.py"),
                        profile.name, str(frames), str(x), str(y), "0"], check=True)
        end_frame, end = after_frame(log, frame + frames + 30)
        print(json.dumps({
            "input": name, "stick": [x, y], "sample_from": frame, "sample_to": end_frame,
            "from": start, "to": end, "delta": [round(b - a, 2) for a, b in zip(start, end)],
        }), flush=True)
        frame, start = end_frame, end


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile")
    args = parser.parse_args()
    if not re.fullmatch(r"qa-card-[a-z0-9-]+", args.profile):
        parser.error("expected a local QA profile")
    run(root / "combat-runs" / args.profile)
