import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/desktop'))
sys.path.insert(0, str(ROOT / 'tools/linux'))
from model import Library
from compiler_key import compiler_key


class ControllerTests(unittest.TestCase):
    def test_windows_uses_shipped_mappings_and_keeps_explicit_overrides(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            library = Library(root / 'data', root / 'program')
            assets = root / 'assets'
            assets.mkdir()
            bundled = assets / 'gamecontrollerdb.txt'
            bundled.write_text('synthetic Windows controller database\n')
            with (patch('model.WINDOWS', True), patch('model.assets_directory', return_value=assets),
                  patch.dict(os.environ, {}, clear=True)):
                automatic = library.game_environment()
                self.assertEqual(automatic['PS2X_GAMEPAD_DATABASE'], str(bundled))
                self.assertNotIn('PS2X_GAMEPAD_MAPPINGS', automatic)
                with patch.dict(os.environ, {'PS2X_GAMEPAD_MAPPINGS': 'D:/my-controller.txt'}):
                    self.assertEqual(library.game_environment()['PS2X_GAMEPAD_MAPPINGS'], 'D:/my-controller.txt')
                    self.assertEqual(library.game_environment()['PS2X_GAMEPAD_DATABASE'], str(bundled))
                    saved = library.directory / 'controllers/gamecontrollerdb.txt'
                    saved.parent.mkdir(parents=True)
                    saved.write_text('synthetic user mapping\n')
                    self.assertEqual(library.game_environment()['PS2X_GAMEPAD_MAPPINGS'], str(saved))
            self.assertEqual(bundled.read_text(), 'synthetic Windows controller database\n')

    def test_saved_controller_profile_is_passed_to_the_game(self):
        with tempfile.TemporaryDirectory() as tmp:
            library = Library(Path(tmp) / 'player', Path(tmp) / 'program')
            profile = library.directory / 'controllers/gamecontrollerdb.txt'
            profile.parent.mkdir(parents=True)
            profile.write_text('synthetic profile fixture\n')
            env = library.game_environment()
            self.assertEqual(env['PS2X_GAMEPAD_MAPPINGS'], str(profile))
            self.assertEqual(profile.read_text(), 'synthetic profile fixture\n')

    def test_environment_mapping_survives_when_no_saved_profile_exists(self):
        with tempfile.TemporaryDirectory() as tmp:
            with patch.dict(os.environ, {'PS2X_GAMEPAD_MAPPINGS': '/tmp/custom-controller.txt'}):
                env = Library(Path(tmp) / 'data', Path(tmp) / 'program').game_environment()
            self.assertEqual(env['PS2X_GAMEPAD_MAPPINGS'], '/tmp/custom-controller.txt')

    def test_setup_tool_update_keeps_native_game_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            kit = Path(tmp)
            (kit / 'bin').mkdir()
            (kit / 'lib').mkdir()
            runtime = kit / 'lib/runtime.a'
            runtime.write_bytes(b'fixture runtime')
            before = compiler_key(kit)
            (kit / 'bin/sotc-input-tool').write_bytes(b'fixture setup program')
            self.assertEqual(before, compiler_key(kit))
            runtime.write_bytes(b'changed fixture runtime')
            self.assertNotEqual(before, compiler_key(kit))
