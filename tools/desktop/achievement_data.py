"""Read the catalog and the runtime's profile-local achievement history."""

from __future__ import annotations

import csv
from dataclasses import dataclass
from datetime import datetime
from itertools import islice
from pathlib import Path


PROGRESS_FILE = "achievements.tsv"
CATALOG_FIELDS = ("id", "rarity", "points", "name_en", "description_en", "name_pt", "description_pt", "icon")
RARITIES = {
    "common": "Comum",
    "uncommon": "Incomum",
    "rare": "Rara",
    "legendary": "Lendária",
}
DATE_FORMATS = {
    "pt": "%d/%m/%Y %H:%M",
    "en": "%b %d, %Y · %H:%M",
    "es": "%d/%m/%Y %H:%M",
    "ja": "%Y/%m/%d %H:%M",
}


@dataclass(frozen=True)
class Achievement:
    id: str
    rarity: str
    name_en: str
    description_en: str
    name_pt: str
    description_pt: str
    icon: str

    def text(self, language: str) -> tuple[str, str]:
        if language == "pt":
            return self.name_pt, self.description_pt
        return self.name_en, self.description_en


def load_catalog(directory: Path) -> tuple[Achievement, ...]:
    with (directory / "catalog.tsv").open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream, delimiter="\t", quoting=csv.QUOTE_NONE)
        if tuple(reader.fieldnames or ()) != CATALOG_FIELDS:
            raise ValueError("Invalid achievement catalog header")
        achievements = []
        seen = set()
        for row in reader:
            icon = row["icon"]
            if (any(not row.get(field) for field in CATALOG_FIELDS) or None in row
                    or row["id"] in seen or row["rarity"] not in RARITIES
                    or icon in (".", "..") or any(part in icon for part in "/\\:")):
                raise ValueError(f"Invalid achievement catalog line {reader.line_num}")
            achievements.append(Achievement(**{field: row[field] for field in Achievement.__dataclass_fields__}))
            seen.add(row["id"])
    if not achievements:
        raise ValueError("Empty achievement catalog")
    return tuple(achievements)


def load_progress(path: Path, known_ids: set[str]) -> dict[str, int]:
    progress = {}
    try:
        with path.open(encoding="utf-8-sig", errors="replace", newline="\n") as stream:
            # Match the runtime journal's record boundaries and read limits.
            for line in islice(stream, 4096):
                if not line.endswith("\n"):
                    break
                record = line.removesuffix("\n").removesuffix("\r")
                if len(record) > 96:
                    continue
                achievement_id, _, value = record.partition("\t")
                if achievement_id not in known_ids or not value.isascii() or not value.isdigit():
                    continue
                timestamp = int(value)
                if 0 < timestamp < (1 << 63):
                    progress[achievement_id] = min(timestamp, progress.get(achievement_id, timestamp))
    except FileNotFoundError:
        pass
    return progress


def unlock_date(timestamp: int, language: str) -> str:
    if not timestamp:
        return ""
    try:
        date = datetime.fromtimestamp(timestamp)
    except (OSError, OverflowError, ValueError):
        return ""
    return date.strftime(DATE_FORMATS.get(language, DATE_FORMATS["en"]))
