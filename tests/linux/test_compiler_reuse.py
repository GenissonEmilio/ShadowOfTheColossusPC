import hashlib
from io import BytesIO
import json
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/linux"))
from reuse_compiler import PLATFORM, PRODUCT, reuse_compiler
import compiler_recipe


class CompilerReuseTests(unittest.TestCase):
    build_id = "1" * 24

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.archive = self.directory / "release.tar.gz"
        self.output = self.directory / "artifacts"

    def write_archive(self, extra=None):
        files = {
            "release.json": json.dumps({"version": "1.2.12", "platform": "linux-x86_64"}).encode(),
            "compiler/manifest.json": json.dumps({"build_id": self.build_id}).encode(),
            "compiler/bin/ps2_recomp": b"compiler fixture",
            "licenses/native/SOURCES.txt": b"license fixture",
            "third-party-sources.tar.gz": b"source fixture",
            "data/launcher.json": b"not part of the kit",
        }
        if extra:
            files.update(extra)
        with tarfile.open(self.archive, "w:gz") as archive:
            for path, contents in files.items():
                member = tarfile.TarInfo(f"{PRODUCT}/{path}")
                member.size = len(contents)
                member.mode = 0o755 if path.endswith("/ps2_recomp") else 0o644
                archive.addfile(member, BytesIO(contents))
        return hashlib.sha256(self.archive.read_bytes()).hexdigest()

    def test_extracts_only_verified_kit_and_preserves_executable(self):
        reuse_compiler(self.archive, "v1.2.12", self.write_archive(), self.build_id, self.output)
        compiler = self.output / "compiler/bin/ps2_recomp"
        self.assertEqual(compiler.read_bytes(), b"compiler fixture")
        self.assertEqual(compiler.stat().st_mode & 0o777, 0o755)
        self.assertTrue((self.output / "distribution-licenses/native/SOURCES.txt").is_file())
        self.assertFalse((self.output / "data").exists())
        self.assertFalse((self.output / "release.json").exists())

    def test_recipe_refresh_preserves_kit_payload_and_uses_distinct_cache_key(self):
        manifest = {"build_id": self.build_id, "link_inputs": ["lib/base.a"],
                    "guest_compile_inputs": "b" * 64}
        version = compiler_recipe.RECIPE_BASE_TAG
        digest = self.write_archive({
            "release.json": json.dumps({"version": version[1:], "platform": PLATFORM}).encode(),
            "compiler/manifest.json": json.dumps(manifest).encode(),
            "compiler/lib/base.a": b"linked archive fixture",
        })
        with self.assertRaisesRegex(ValueError, "exact published"):
            reuse_compiler(self.archive, version, digest, self.build_id, self.output, recipe_refresh=True)
        self.assertFalse((self.output / "compiler").exists())

        with (patch.object(compiler_recipe, "VERSION", compiler_recipe.RECIPE_VERSION),
              patch.dict(compiler_recipe.RECIPE_BASE_SHA256, {PLATFORM: digest})):
            reuse_compiler(self.archive, version, digest, self.build_id, self.output, recipe_refresh=True)

        kit = self.output / "compiler"
        new = json.loads((kit / "manifest.json").read_text(encoding="utf-8"))
        self.assertNotEqual(new.pop("build_id"), manifest.pop("build_id"))
        self.assertEqual(new.pop("compatible_build_ids"), [self.build_id])
        self.assertEqual(new, manifest)
        self.assertEqual((kit / "bin/ps2_recomp").read_bytes(), b"compiler fixture")
        self.assertEqual((kit / "lib/base.a").read_bytes(), b"linked archive fixture")

    def test_rejects_mismatched_download_and_compiler_id(self):
        digest = self.write_archive()
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            reuse_compiler(self.archive, "v1.2.12", "0" * 64, self.build_id, self.output)
        with self.assertRaisesRegex(ValueError, "build_id mismatch"):
            reuse_compiler(self.archive, "v1.2.12", digest, "2" * 24, self.output)
        self.assertFalse((self.output / "compiler").exists())

    def test_rejects_escape_from_kit(self):
        digest = self.write_archive({"compiler/../../unexpected": b"unexpected"})
        with self.assertRaisesRegex(ValueError, "Unexpected link or path"):
            reuse_compiler(self.archive, "v1.2.12", digest, self.build_id, self.output)
        self.assertEqual(list(self.output.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
