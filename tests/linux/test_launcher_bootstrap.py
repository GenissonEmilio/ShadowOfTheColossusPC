"""Headless entries work without importing the graphical launcher's services."""
import builtins
from pathlib import Path
import runpy
import sys
import types
import unittest
from unittest.mock import patch


ENTRY = Path(__file__).resolve().parents[2] / "tools/desktop/main.py"
GUI_SERVICES = {"model", "graphics", "gamepad", "launcher_audio", "texture_mods", "updates", "gi"}


class HeadlessBootstrapTests(unittest.TestCase):
    def dispatch(self, arguments, modules):
        importer = builtins.__import__

        def without_gui(name, *args, **kwargs):
            if name.split(".", 1)[0] in GUI_SERVICES:
                raise AssertionError(f"Headless entry imported {name}")
            return importer(name, *args, **kwargs)

        with patch.dict(sys.modules, modules), patch.object(sys, "argv", [str(ENTRY), *arguments]), \
                patch.object(sys, "path", list(sys.path)), patch("builtins.__import__", without_gui):
            runpy.run_path(str(ENTRY), run_name="__main__")

    def test_pipeline_helper_dispatches_without_gui_services(self):
        calls = []
        module = types.ModuleType("pipeline")
        module.helper = lambda *args: calls.append(args)
        with self.assertRaises(SystemExit) as stopped:
            self.dispatch(["--pipeline-helper", "source á", "gen_config", "input", "config"], {"pipeline": module})
        self.assertEqual(stopped.exception.code, 0)
        self.assertEqual(calls, [("source á", "gen_config", ["input", "config"])])

    def test_helper_errors_propagate_without_gui_fallback(self):
        module = types.ModuleType("pipeline")

        def fail(*args):
            raise ValueError("invalid helper input")

        module.helper = fail
        with self.assertRaisesRegex(ValueError, "invalid helper input"):
            self.dispatch(["--pipeline-helper", "source", "symbols"], {"pipeline": module})

    def test_prepare_and_play_keep_arguments_and_exit_status(self):
        for arguments in (["--prepare", "--rom", "disc.iso"], ["--play", "--data-dir", "profile"]):
            with self.subTest(arguments=arguments):
                calls = []
                module = types.ModuleType("recomp_cli")

                def run(args):
                    calls.append(args)
                    return 17

                module.run = run
                with self.assertRaises(SystemExit) as stopped:
                    self.dispatch(arguments, {"recomp_cli": module})
                self.assertEqual(stopped.exception.code, 17)
                self.assertEqual(calls, [arguments])
