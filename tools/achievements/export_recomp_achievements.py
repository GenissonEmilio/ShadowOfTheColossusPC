#!/usr/bin/env python3
"""Export the campaign catalog for the RecompLauncher developer hub or List Builder."""

import argparse
import csv
import json
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
CATALOG = REPO_ROOT / "game/achievements/catalog.tsv"
METADATA = REPO_ROOT / "game/recomp-achievements.json"
ICON_URL = (
    "https://raw.githubusercontent.com/GenissonEmilio/ShadowOfTheColossusPC/"
    "main/game/achievements/"
)
EVENTS = [f"colossus_{number:02d}" for number in range(1, 17)] + ["campaign_complete"]
CAPTION_FIELDS = {
    "name_en": 80,
    "description_en": 240,
    "name_pt": 80,
    "description_pt": 240,
}


def read_achievements(catalog: Path) -> list[dict]:
    by_event = {}
    with catalog.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.DictReader(stream, delimiter="\t", quoting=csv.QUOTE_NONE)
        required = {"id", "points", "icon", *CAPTION_FIELDS}
        if not required.issubset(rows.fieldnames or ()):
            raise ValueError("Missing required fields in achievement catalog header")

        for row in rows:
            event = row["id"]
            if event not in EVENTS or event in by_event:
                raise ValueError(f"Unexpected or repeated achievement event {event!r}")

            for field, limit in CAPTION_FIELDS.items():
                value = (row[field] or "").strip()
                if not 0 < len(value) <= limit:
                    raise ValueError(f"{event}: {field} must contain 1 to {limit} characters")
                row[field] = value

            points = row["points"]
            if points not in {"5", "10", "25", "50"}:
                raise ValueError(f"{event}: unsupported points value {points!r}")
            icon = row["icon"]
            if icon != f"{event}.png" or not (catalog.parent / icon).is_file():
                raise ValueError(f"{event}: expected icon {event}.png next to the catalog")

            by_event[event] = {
                "id": EVENTS.index(event) + 1,
                "title": row["name_en"],
                "description": row["description_en"],
                "points": int(points),
                "type": "win" if event == "campaign_complete" else "progression",
                "event": event,
                "icon": ICON_URL + icon,
                "tr": {
                    "pt-BR": {"title": row["name_pt"], "description": row["description_pt"]}
                },
            }

    missing = [event for event in EVENTS if event not in by_event]
    if missing:
        raise ValueError(f"Missing achievement events: {', '.join(missing)}")
    return [by_event[event] for event in EVENTS]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="output JSON file")
    parser.add_argument(
        "--versions", help="optional RecompLauncher version filter for verified releases"
    )
    args = parser.parse_args()

    try:
        achievement_list = json.loads(METADATA.read_text(encoding="utf-8"))
        if args.versions:
            achievement_list["versions"] = args.versions
        achievement_list["achievements"] = read_achievements(CATALOG)
        data = json.dumps(achievement_list, ensure_ascii=False, indent=2) + "\n"
        args.output.write_text(data, encoding="utf-8")
    except (ValueError, OSError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
