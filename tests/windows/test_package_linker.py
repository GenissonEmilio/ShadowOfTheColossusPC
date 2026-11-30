"""Check that the staged Windows linker affects relinking only."""

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/windows"))
import package


class LinkerPackageTests(unittest.TestCase):
    def test_linker_bytes_and_version_change_only_the_full_kit_id(self):
        with tempfile.TemporaryDirectory() as temporary:
            compiler = Path(temporary) / "compiler"
            link_input = "lib/base.a"
            paths = (
                package.LLD_EXECUTABLE, "bin/ps2_recomp.exe", "toolchain/bin/clang++.exe",
                "lib/utf8.o", link_input, "source/tools/desktop/pipeline.py",
                "source/tools/build_elf.py", "source/tools/elfmini.py", "source/tools/funcmap_elf.py",
                "source/tools/gen_config.py", "source/tools/xff.py", "source/tools/modimage.py",
                "source/game/scus.toml", "source/game/sces.toml",
                "source/tools/windows/compiler_manifest.py", "source/tools/windows/utf8.manifest",
            )
            for relative in paths:
                path = compiler / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(relative, encoding="utf-8")

            def manifest():
                package.write_compiler_manifest(compiler, [link_input])
                return json.loads((compiler / "manifest.json").read_text(encoding="utf-8"))

            with patch.object(package, "run", return_value="lld version 1") as pacman:
                first = manifest()
                self.assertIn(package.UCRT_PACKAGE + "lld", pacman.call_args.args)
                self.assertNotIn("lld", package.COMPILER_PACKAGES)
                linker = compiler / package.LLD_EXECUTABLE
                self.assertEqual(first["guest_linker"], {"driver": "clang-lld", "sha256": package.sha256(linker)})

                linker.write_bytes(b"another UTF-8 linker binary")
                changed_binary = manifest()
                self.assertNotEqual(first["build_id"], changed_binary["build_id"])
                self.assertNotEqual(first["guest_linker"], changed_binary["guest_linker"])
                self.assertEqual(first["guest_compile_inputs"], changed_binary["guest_compile_inputs"])

                pacman.return_value = "lld version 2"
                changed_version = manifest()
                self.assertNotEqual(changed_binary["build_id"], changed_version["build_id"])
                self.assertEqual(changed_version["guest_linker"], changed_binary["guest_linker"])
                self.assertEqual(changed_version["guest_compile_inputs"], changed_binary["guest_compile_inputs"])

    def test_reused_legacy_kit_keeps_its_original_manifest(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            archive = home / "legacy.zip"
            manifest = {"build_id": "legacy", "link_inputs": ["lib/base.a"]}
            with zipfile.ZipFile(archive, "w") as prior:
                prior.writestr(f"{package.PRODUCT}/release.json", json.dumps({"platform": package.PLATFORM}))
                prior.writestr(f"{package.PRODUCT}/compiler/manifest.json", json.dumps(manifest))
            installed = home / package.PRODUCT
            package.reuse_compiler(installed, archive, package.sha256(archive), manifest["build_id"])
            self.assertEqual(json.loads((installed / "compiler/manifest.json").read_text(encoding="utf-8")), manifest)


if __name__ == "__main__":
    unittest.main()
