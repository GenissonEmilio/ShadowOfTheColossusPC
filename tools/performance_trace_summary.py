#!/usr/bin/env python3
"""Summarize opt-in diagnostic traces without adding unlike clock domains.

Only completed measurements are included. Wall/CPU and GPU elapsed time are
reported independently, since stages and different frames can overlap.
"""
import argparse
from collections import defaultdict
import json
import math
from pathlib import Path
import re
import statistics

FIELD = re.compile(r"([A-Za-z][A-Za-z0-9]*)=([^\s]+)")


def duration_summary(values):
    values = sorted(values)
    return {
        "samples": len(values),
        "p50_ms": statistics.median(values),
        "p95_ms": values[math.ceil(len(values) * 0.95) - 1],
        "p99_ms": values[math.ceil(len(values) * 0.99) - 1],
        "max_ms": values[-1],
    }


def summarize(lines):
    durations = defaultdict(list)
    counts = defaultdict(int)
    drops = defaultdict(int)
    statuses = defaultdict(list)
    ignored = 0
    for line in lines:
        if line.startswith("[frame-trace] "):
            fields = dict(FIELD.findall(line))
            # Wall and OS CPU durations belong to one measured stage, not
            # to a full frame; neither should be added to GPU elapsed time.
            stage = fields.get("stage")
            kind = fields.get("idKind")
            if not stage or not kind:
                ignored += 1
                continue
            for key, metric in (("wallUs", "wall"), ("cpuUs", "cpu")):
                raw = fields.get(key)
                if raw and raw.isdecimal():
                    durations[(kind, stage, metric)].append(int(raw) / 1000)
            counts[(kind, stage)] += 1
        elif line.startswith("[gl-timer] "):
            fields = dict(FIELD.findall(line))
            kind = fields.get("idKind", fields.get("context", "unknown"))
            if fields.get("status"):
                context = fields.get("context", kind)
                if fields["status"] not in statuses[context]:
                    statuses[context].append(fields["status"])
                continue
            if fields.get("dropped", "").isdecimal():
                drops[fields.get("context", kind)] += int(fields["dropped"])
                continue
            stage, duration = fields.get("pass"), fields.get("gpuNs", "")
            if not stage or not duration.isdecimal():
                ignored += 1
                continue
            durations[(kind, stage, "gpu")].append(int(duration) / 1_000_000)
            counts[(kind, stage)] += 1
    return {
        "stages": [
            {"id_kind": kind, "stage": stage, "metric": metric, **duration_summary(values)}
            for (kind, stage, metric), values in sorted(durations.items())
        ],
        "records": [
            {"id_kind": kind, "stage": stage, "records": count}
            for (kind, stage), count in sorted(counts.items())
        ],
        "gpu_dropped_reports": dict(drops),
        "gpu_timer_status": dict(statuses),
        "unrecognized_diagnostic_records": ignored,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Runtime stderr / last-game.log from a diagnostic run")
    parser.add_argument("-o", "--out", type=Path, help="Write JSON here instead of stdout")
    args = parser.parse_args()
    with args.log.open(encoding="utf-8", errors="replace") as f:
        report = summarize(f)
    output = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if args.out:
        args.out.write_text(output, encoding="utf-8")
    else:
        print(output, end="")


if __name__ == "__main__":
    main()
