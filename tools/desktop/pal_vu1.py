"""Recreate verified VU1 microcode images from a locally imported PAL disc."""
import argparse
from hashlib import sha256
from pathlib import Path

SIZE = 0x4000
MANAGER_SHA256 = "2de4d80eed7ff6c89b34b587ee1ced8792921e2a7c80d7e92a4fbb1481f1461a"

# For each image, ordered VIF MPG upload spans: source offset in MANAGER.XFF,
# destination byte offset and length. Holes retain bytes of the preceding image.
common_0 = [
    (0x10a040, 0x0000, 0x800), (0x10a848, 0x0800, 0x800),
    (0x10b050, 0x1000, 0x800), (0x10b858, 0x1800, 0x800),
    (0x10c060, 0x2000, 0x800), (0x10c868, 0x2800, 0x800),
    (0x10d070, 0x3000, 0x800), (0x10d878, 0x3800, 0x3e8),
]
common_1 = [
    (0x107b20, 0x0000, 0x800), (0x108328, 0x0800, 0x800),
    (0x108b30, 0x1000, 0x800), (0x109338, 0x1800, 0x800),
    (0x109b40, 0x2000, 0x4e0), (0x113fe0, 0x24e0, 0x320),
    (0x114308, 0x2800, 0x800), (0x114b10, 0x3000, 0x470),
    (0x110078, 0x3470, 0x428), (0x1104a8, 0x3898, 0x358),
]
recipes = [
    ("059698f3510c1559", common_0,
     "0010 0040 0030 0020 0080 0598 0100 07f0 0830 0840 0140 09b8 09f8 0a08 0130 0920 0960 0970"),
    ("b504a9807e5b3ffb", common_0 + [
        (0x110820, 0x0000, 0x800), (0x111028, 0x0800, 0x800), (0x111830, 0x1000, 0x290)],
     "0000 01e0"),
    ("e471dbf32c916ebd", common_1,
     "0000 0088 2130 0b98 2188 21e8 2330 2290 2200 23c8 2150 1eb8 2190 1f38 21c0 2148 "
     "2160 1fb0 21d0 21a8 21c8 2438 2138 2468 1160 1278 2158 21a0 13d8 0aa8 2198 1df0 2120 "
     "1340 14e0 0f38 0e48 21e0 1ec0 2358 23d8 2298 22a8 1e10 20d8 2378 2388 0ef0 0fb0 2180 "
     "2168 21b0 2280 23a8 1fd0 2170 21d8 1e20 2270 1230 0f40 2140 1ea0"),
    ("f40e22b1ef541d18", common_1 + [
        (0x111ae0, 0x0000, 0x800), (0x1122e8, 0x0800, 0x800), (0x112af0, 0x1000, 0x800),
        (0x1132f8, 0x1800, 0x800), (0x113b00, 0x2000, 0x800)],
     "0010 0040 0030 0020 0080 05b0 00a0 0710 0090 0628 0648 0698 0140 0aa0 0ac0 0af8"),
]

def hash_image(data):
    digest = 1469598103934665603
    for value in data:
        digest = ((digest ^ value) * 1099511628211) & ((1 << 64) - 1)
    return f"{digest:016x}"

class UnsupportedManager(ValueError):
    """The imported MANAGER.XFF does not match the known PAL revision."""


def verified_images(source):
    manager = source.read_bytes()
    if sha256(manager).hexdigest() != MANAGER_SHA256:
        raise UnsupportedManager("Unsupported MANAGER.XFF revision for the PAL VU1 recipe")
    verified = []
    for name, spans, entries in recipes:
        image = bytearray(SIZE)
        for start, destination, length in spans:
            if start + length > len(manager) or destination + length > SIZE:
                raise ValueError("Unexpected PAL MANAGER.XFF size")
            image[destination:destination + length] = manager[start:start + length]
        if hash_image(image) != name:
            raise ValueError(f"PAL VU1 image {name} does not match")
        verified.append((name, image, entries))
    return verified


def write_images(images, output):
    output.mkdir(parents=True, exist_ok=True)
    for name, image, entries in images:
        (output / f"{name}.bin").write_bytes(image)
        (output / f"{name}.entries").write_text("\n".join(entries.split()) + "\n", encoding="ascii")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manager", type=Path, help="MANAGER.XFF from your imported PAL disc")
    parser.add_argument("output", type=Path, help="directory for local VU1 generator inputs")
    args = parser.parse_args()
    images = verified_images(args.manager)
    write_images(images, args.output)
    print(f"Verified {len(images)} matched VU1 images")
