"""ROM-free checks for the preparation kit's pins and APK payload rules."""

import argparse
import io
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
import zipfile

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from stage_on_device_kit import LLVM, PYTHON, REPO, native, sha256
from verify_on_device_apk import REQUIRED_KIT_ENTRIES, VULKAN_KIT_ENTRY, verify_kit

sys.path.insert(0, str(REPO / "tools"))
from reconstruct_xff import relocate, verified_bytes
from xff import R_MIPS_26, R_MIPS_32, R_MIPS_HI16, R_MIPS_LO16, Reloc, RelocTable


class KitTests(unittest.TestCase):
    def verify_entries(self, extra=None):
        buffer = io.BytesIO()
        with zipfile.ZipFile(buffer, "w") as archive:
            for name in REQUIRED_KIT_ENTRIES:
                archive.writestr(name, b"")
            if extra:
                archive.writestr(extra, b"")
        with zipfile.ZipFile(buffer) as archive:
            verify_kit(archive)

    def test_kit_allowlist(self):
        self.verify_entries()
        self.verify_entries(VULKAN_KIT_ENTRY)
        for entry in ("game/NICO.DAT", "lib/libps2EntryRunner.so", "lib/renamed-guest.a",
                      "tools/output/register_functions.cpp", "../payload", "tools\\payload"):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                self.verify_entries(entry)

    def test_alignment(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "runner.so"
            image = bytearray(120)
            image[:6] = b"\x7fELF\x02\x01"
            struct.pack_into("<HH", image, 16, 3, 183)
            struct.pack_into("<Q14xHH", image, 32, 64, 56, 1)
            struct.pack_into("<IIQQQQQQ", image, 64, 1, 5, 0, 0, 0, 120, 120, 16384)
            path.write_bytes(image)
            native(path)
            with self.assertRaises(ValueError):
                native(path, executable=True)
            struct.pack_into("<Q", image, 112, 4096)
            path.write_bytes(image)
            with self.assertRaises(ValueError):
                native(path)

    def test_static_relocations_preserve_opcode_and_pair_hi_lo(self):
        words = (0x3C080000, 0x25088000, 0x0C000003, 0x20)
        types = (R_MIPS_HI16, R_MIPS_LO16, R_MIPS_26, R_MIPS_32)
        original = struct.pack("<4I", *words)
        table = RelocTable(9, 0, [Reloc(i * 4, kind, 0, word) for i, (kind, word) in enumerate(zip(types, words))])
        xff = SimpleNamespace(path=Path("synthetic.XFF"), sections=[None], reloc_tables=[table],
                              section_bytes=lambda _: original)
        contents = {0: bytearray(original)}
        relocate(xff, [0x18000], contents)
        self.assertEqual(struct.unpack("<4I", contents[0]), (0x3C080001, 0x25080000, 0x0C006003, 0x18020))

        table.relocs = table.relocs[:1]
        with self.assertRaisesRegex(ValueError, "unpaired HI16"):
            relocate(xff, [0x18000], contents)

    def test_static_input_is_pinned_before_parsing(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "disc.XFF"
            path.write_bytes(b"synthetic")
            expected = sha256(path)
            self.assertEqual(verified_bytes(path, expected), b"synthetic")
            path.write_bytes(b"mismatched")
            with self.assertRaisesRegex(ValueError, "unsupported disc revision"):
                verified_bytes(path, expected)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--downloads", type=Path)
    parser.add_argument("--staged-kit", type=Path)
    args = parser.parse_args()
    result = unittest.TextTestRunner().run(unittest.defaultTestLoader.loadTestsFromTestCase(KitTests))
    if not result.wasSuccessful():
        raise SystemExit(1)
    if args.downloads:
        for filename, pin in (("clang.tar.xz", LLVM), ("python.tar.gz", PYTHON)):
            if sha256(args.downloads / filename) != pin[1]:
                parser.exit(1, f"Download SHA-256 mismatch: {filename}\n")
        print("Compiler and CPython archive pins verified.")
    if args.staged_kit:
        with zipfile.ZipFile(args.staged_kit / "assets/sotc-ondevice.zip") as archive:
            verify_kit(archive)
        print("Embedded kit payload verified.")


if __name__ == "__main__":
    main()
