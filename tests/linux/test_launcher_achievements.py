#!/usr/bin/env python3
"""Test the desktop achievement catalog and profile reader without GTK or a disc."""

from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/desktop"))

from achievement_data import load_catalog, load_progress, unlock_date


class AchievementDataTests(unittest.TestCase):
    def test_catalog_has_localized_entries_and_icons(self):
        directory = ROOT / "game/achievements"
        catalog = load_catalog(directory)
        expected = {f"colossus_{number:02}" for number in range(1, 17)} | {"campaign_complete"}
        self.assertLessEqual(expected, {entry.id for entry in catalog})
        for entry in catalog:
            with self.subTest(id=entry.id):
                self.assertNotEqual(entry.text("pt"), entry.text("en"))
                self.assertTrue((directory / entry.icon).is_file())

    def test_missing_file_means_no_earned_achievements(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "achievements.tsv"
            self.assertEqual(load_progress(path, {"colossus_01"}), {})
            self.assertFalse(path.exists())

    def test_read_known_unlocks_and_preserve_first_timestamp(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "achievements.tsv"
            path.write_text("colossus_01\t100\ncolossus_01\t200\ncolossus_01\t0\n"
                            "colossus_02\t0\ncolossus_03\tinvalid\nunknown\t300\n"
                            "colossus_04\t\ncolossus_05\t9223372036854775808\n", encoding="utf-8")
            known = {f"colossus_{number:02}" for number in range(1, 6)}
            self.assertEqual(load_progress(path, known), {"colossus_01": 100})

    def test_ignore_torn_tail_and_accept_later_complete_record(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "achievements.tsv"
            path.write_bytes(b"\ncolossus_01\t100\r\ncolossus_02\t20")
            known = {f"colossus_{number:02}" for number in range(1, 4)}
            self.assertEqual(load_progress(path, known), {"colossus_01": 100})
            path.write_bytes(b"\ncolossus_01\t100\ncolossus_02\t\ncolossus_03\t300\n")
            self.assertEqual(load_progress(path, known), {"colossus_01": 100, "colossus_03": 300})

    def test_optional_unlock_time_can_be_displayed_safely(self):
        self.assertTrue(unlock_date(1796688000, "pt"))
        self.assertEqual(unlock_date(0, "en"), "")
        self.assertEqual(unlock_date(10 ** 30, "en"), "")


if __name__ == "__main__":
    unittest.main()
