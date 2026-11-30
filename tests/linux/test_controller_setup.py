"""Launcher/helper language and completion contract without a GTK display."""
import ast
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/desktop'))
import language


class ControllerSetupTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()
        self.tool = self.root / 'sotc-input-tool'
        self.tool.touch()
        source = ast.parse((ROOT / 'tools/desktop/main.py').read_text(encoding='utf-8'))
        launcher = next(node for node in source.body if isinstance(node, ast.ClassDef) and node.name == 'Launcher')
        methods = [node for node in launcher.body if isinstance(node, ast.FunctionDef) and
                   node.name in ('configure_controller', 'watch_controller')]
        self.process = Mock()
        self.popen = Mock(return_value=self.process)
        old_language = language.active
        language.activate('en')
        self.addCleanup(language.activate, old_language)
        scope = {'subprocess': types.SimpleNamespace(Popen=self.popen, STDOUT=-2),
                 'GLib': Mock(), 'tr': language.translate}
        exec(compile(ast.Module(body=methods, type_ignores=[]), 'launcher-controller-contract', 'exec'), scope)
        self.methods = scope
        self.launcher = types.SimpleNamespace(
            busy=False, process=None, controller_process=None, preferences={'language': 'en'},
            library=types.SimpleNamespace(program=self.root, directory=self.root / 'data',
                game_environment=Mock(return_value={'PS2X_GAMEPAD_DATABASE': 'bundled-db.txt'})),
            gamepad=Mock(), controller_status=Mock(), controller_button=Mock(),
            refresh_prepare_controls=Mock(), watch_controller=Mock(), error=Mock())

    def test_english_language_and_mapping_environment_reach_the_helper(self):
        with patch('pipeline.compiler_tool', return_value=self.tool):
            self.methods['configure_controller'](self.launcher)
        profile = self.launcher.library.directory / 'controllers/gamecontrollerdb.txt'
        self.assertEqual(self.popen.call_args.args[0],
                         [str(self.tool), '--output', str(profile), '--language', 'en'])
        self.assertEqual(self.popen.call_args.kwargs['env']['PS2X_GAMEPAD_DATABASE'], 'bundled-db.txt')
        self.assertFalse(profile.exists())
        self.assertEqual(self.launcher.controller_process, self.process)
        self.launcher.error.assert_not_called()

    def test_automatic_completion_does_not_claim_a_manual_profile_was_written(self):
        self.process.poll.return_value = 3
        self.launcher.controller_process = self.process
        self.assertFalse(self.methods['watch_controller'](self.launcher))
        self.assertIsNone(self.launcher.controller_process)
        self.launcher.controller_status.set_text.assert_called_once_with(
            'Controller recognized automatically. The default buttons are ready to play.')
        self.assertFalse((self.launcher.library.directory / 'controllers/gamecontrollerdb.txt').exists())
        self.launcher.controller_button.set_sensitive.assert_called_once_with(True)


if __name__ == '__main__':
    unittest.main()
