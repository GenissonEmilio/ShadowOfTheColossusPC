import contextlib
import hashlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/desktop"))
from graphics import GRAPHICS_PROFILES, RECOMP_SETTINGS_KEYS, GameGraphics, Graphics
from import_disc import identify_disc
from language import GRAPHICS_APIS, PAL_RENDERERS, PREFERENCES
from model import Library, atomic_json
from pipeline import BOOT, PAL_BOOT, Pipeline, executable_name
from recomp_cli import run


class RecompLauncherTests(unittest.TestCase):
    def bundled_clang(self, program):
        clang = program / "compiler/toolchain/bin" / executable_name("clang++")
        clang.parent.mkdir(parents=True)
        clang.touch()

    def test_profile_uses_real_settings_and_shared_data_path(self):
        profile = json.loads((ROOT / "recomplauncher.json").read_text())
        self.assertEqual(profile["game"]["check"]["iso9660"], "NICO.DAT")
        self.assertEqual(profile["start"]["program"], profile["prepare"]["program"])
        profile_path = "{local}/ShadowOfTheColossusPC"
        self.assertEqual(profile["start"]["args"], ["--play", "--data-dir", profile_path])
        self.assertEqual(profile["prepare"]["args"], ["--prepare", "--rom", "{game}", "--data-dir", profile_path])
        self.assertEqual(profile["config"][0]["file"], [{"path": profile_path + "/player/celosia_settings.cfg"}])
        files = {config["id"]: config for config in profile["config"]}
        self.assertEqual(set(files["main"]["new"]), set(RECOMP_SETTINGS_KEYS))
        self.assertEqual(files["launcher"]["format"], "json")
        self.assertEqual(files["launcher"]["file"], [{"path": profile_path + "/" + PREFERENCES}])
        self.assertEqual(json.loads(files["launcher"]["new"]["pal_renderer"]), "auto")
        self.assertEqual(json.loads(files["launcher"]["new"]["graphics_api"]), "auto")
        for option in profile["settings"]:
            defaults = files[option.get("in", "main")]["new"]
            for key, value in option["defaults"].items():
                self.assertEqual(defaults[key], value)
            for choice in option["choices"]:
                self.assertLessEqual(choice["set"].keys(), defaults.keys())
        quality = next(option for option in profile["settings"] if option["id"] == "quality_preset")
        self.assertEqual([choice["set"]["quality_preset"] for choice in quality["choices"]],
                         [preset for preset, _ in GRAPHICS_PROFILES] + ["4"])
        renderer = next(option for option in profile["settings"] if option["id"] == "pal_renderer")
        self.assertEqual(tuple(json.loads(choice["set"]["pal_renderer"]) for choice in renderer["choices"]), PAL_RENDERERS)
        api = next(option for option in profile["settings"] if option["id"] == "graphics_api")
        self.assertEqual(api["in"], "launcher")
        self.assertEqual(tuple(json.loads(choice["set"]["graphics_api"]) for choice in api["choices"]), GRAPHICS_APIS)
        for key in ("infinite_health", "infinite_grip"):
            option = next(option for option in profile["settings"] if option["id"] == key)
            self.assertEqual(option["in"], "launcher")
            self.assertIs(json.loads(option["defaults"][key]), False)
            self.assertEqual([json.loads(choice["set"][key]) for choice in option["choices"]], [False, True])

    def test_pal_play_uses_profile_renderer_and_keeps_visible_original_boot(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            library = Library(root / "data", root / "program")
            boot = root / PAL_BOOT
            boot.touch()
            library.state = {"disc": str(boot)}
            game = root / executable_name("game")
            with (patch("recomp_cli.Library.for_launch", return_value=library),
                  patch.object(library, "prepare_game", return_value=game),
                  patch.dict("os.environ", {"SOTC_PAL_NATIVE_PREVIEW": "present", "PS2X_HIDDEN_WINDOW": "1",
                                             "SOTC_PAL_NATIVE_COMPARE": "1", "SOTC_PAL_NATIVE_SKIN_COMPARE": "1",
                                             "PS2X_GS_NODRAW": "1", "PS2X_MODULE_CAPTURE": "1",
                                             "SOTC_GRAPHICS_API": ""}),
                  patch("gpu.prefer_windows_gpu"), patch("gpu.prefer_discrete_gpu"),
                  patch("model.subprocess.Popen", return_value=Mock(wait=Mock(return_value=0))) as play):
                cases = (
                    ("linux", {}, "native"),
                    ("win32", {}, "native"),
                    ("win32", {"pal_renderer": "auto"}, "native"),
                    ("win32", {"pal_renderer": "gs"}, "gs"),
                    ("linux", {"pal_renderer": "native", "graphics_api": "vulkan"}, "native"),
                    ("win32", {"pal_renderer": "native"}, "native"),
                    ("linux", {"pal_renderer": "gs", "graphics_api": "opengl"}, "gs"),
                    ("linux", {"pal_renderer": "auto"}, "native"),
                    ("linux", {"pal_renderer": "present"}, "native"),
                )
                for platform, saved, mode in cases:
                    with self.subTest(platform=platform, saved=saved), patch("model.sys.platform", platform):
                        atomic_json(library.directory / PREFERENCES, saved)
                        self.assertEqual(run(["--play", "--data-dir", str(library.directory)]), 0)
                        self.assertEqual(play.call_args.args[0], [str(game), str(boot)])
                        environment = play.call_args.kwargs["env"]
                        self.assertEqual(environment["SOTC_NATIVE"], "0")
                        self.assertEqual(environment["SOTC_NATIVE_GL"], "1")
                        self.assertEqual(environment["SOTC_GRAPHICS_API"], saved.get("graphics_api", "auto"))
                        self.assertEqual(environment["PS2X_NATIVE_IOP_BOOT"], "0")
                        self.assertNotIn("PS2X_HIDDEN_WINDOW", environment)
                        self.assertNotIn("PS2X_MODULE_CAPTURE", environment)
                        self.assertNotIn("SOTC_PAL_NATIVE_COMPARE", environment)
                        self.assertNotIn("SOTC_PAL_NATIVE_SKIN_COMPARE", environment)
                        self.assertEqual(environment.get("SOTC_PAL_NATIVE_PREVIEW"), "play" if mode == "native" else None)
                        self.assertEqual(environment.get("PS2X_GS_NODRAW"), "1" if mode == "native" else None)
                        self.assertIn(f"[launcher] pal_renderer={mode}\n",
                                      (library.directory / "last-game.log").read_text())

                atomic_json(library.directory / PREFERENCES, {"pal_renderer": "native"})
                library.launch(test=True)
                environment = play.call_args.kwargs["env"]
                self.assertEqual(environment["SOTC_PAL_NATIVE_PREVIEW"], "play")
                self.assertEqual(environment["PS2X_HIDDEN_WINDOW"], "1")
                self.assertEqual(environment["PS2X_EXIT_AT_FRAME"], "600")
                self.assertNotIn("PS2X_MODULE_CAPTURE", environment)
                with patch.dict("os.environ", {"PS2X_EXIT_AT_FRAME": "4000", "SOTC_GRAPHICS_API": "vulkan"}):
                    library.launch(test=True)
                self.assertEqual(play.call_args.kwargs["env"]["PS2X_EXIT_AT_FRAME"], "4000")
                self.assertEqual(play.call_args.kwargs["env"]["SOTC_GRAPHICS_API"], "vulkan")

    def test_play_reports_vulkan_fallback_and_retries_saved_api_on_restart(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            library = Library(root / "data", root / "program")
            boot = root / BOOT
            boot.touch()
            library.state = {"disc": str(boot)}
            game = root / executable_name("game")
            choices = library.directory / PREFERENCES
            atomic_json(choices, {"graphics_api": "vulkan"})
            graphics = Graphics(library)
            display = (
                ("[graphics] Vulkan startup failed; using OpenGL: no compatible device\n"
                 "[graphics] active=opengl", GameGraphics("vulkan", "opengl", True)),
                ("[graphics] active=vulkan mode=direct\n[graphics] Vulkan first frame presented",
                 GameGraphics("vulkan", "vulkan")),
                ("[graphics] active=opengl", GameGraphics("vulkan", "opengl")),
                ("[graphics] active=opengl", GameGraphics("opengl", "opengl")),
            )

            def start(command, *, env, stdout, **options):
                self.assertEqual(command, [str(game), str(boot)])
                self.assertEqual(env["SOTC_GRAPHICS_API"], expected.requested)
                self.assertEqual(env.get("SOTC_VULKAN_DIAGNOSTIC"), diagnostic)
                print(runtime_log, file=stdout, flush=True)
                return Mock(wait=Mock(return_value=0))

            with (patch("recomp_cli.Library.for_launch", return_value=library),
                  patch.object(library, "prepare_game", return_value=game),
                  patch("gpu.prefer_windows_gpu"), patch("gpu.prefer_discrete_gpu"),
                  patch("model.subprocess.Popen", side_effect=start)):
                for (runtime_log, expected), diagnostic in zip(display, (None, None, "readback", None)):
                    with self.subTest(expected=expected, diagnostic=diagnostic):
                        if expected.requested == "opengl":
                            atomic_json(choices, {"graphics_api": "opengl"})
                        stderr = io.StringIO()
                        with (patch.dict("os.environ") as environment, contextlib.redirect_stderr(stderr)):
                            environment.pop("SOTC_GRAPHICS_API", None)
                            environment.pop("SOTC_VULKAN_DIAGNOSTIC", None)
                            if diagnostic:
                                environment["SOTC_VULKAN_DIAGNOSTIC"] = diagnostic
                            self.assertEqual(run(["--play", "--data-dir", str(library.directory)]), 0)
                        self.assertEqual(graphics.last_game_api(), expected)
                        self.assertEqual("The game started with OpenGL." in stderr.getvalue(), expected.fallback)
                        self.assertEqual(json.loads(choices.read_text())["graphics_api"], expected.requested)

    def test_setup_and_play_reuse_completed_game_and_external_settings(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            library = Library(root / "data with spaces", root / "program")
            rom = root / "Sony PS2.iso"
            rom.touch()
            source_id = hashlib.sha256(f"{rom}\0{rom.stat().st_size}\0{rom.stat().st_mtime_ns}".encode()).hexdigest()[:20]
            boot = library.directory / "discs" / source_id / BOOT
            boot.parent.mkdir(parents=True)
            boot.touch()
            (boot.parent / "SYSTEM.CNF").write_text(f"BOOT2 = cdrom0:\\{BOOT};1\n")
            build_id = "v098-test-cache"
            atomic_json(library.program / "compiler/manifest.json", {"build_id": build_id, "link_inputs": []})
            self.bundled_clang(library.program)
            work = library.directory / "builds" / build_id
            game = work / "gamecore" / executable_name("game")
            game.parent.mkdir(parents=True)
            game.write_bytes(b"previously compiled fixture")
            atomic_json(work / "complete.json", {"sha256": hashlib.sha256(game.read_bytes()).hexdigest()})
            graphics = Graphics(library)
            graphics.config.parent.mkdir()
            graphics.config.write_text(
                "render_scale=2.500\nfullscreen = 0\nscreen = 3\nvsync = 0\nvolume = 7\n"
                "language = 2\ncampaign_language = 2\ncap30 = 1\ndbg_frame_log = 1\n")
            atomic_json(library.directory / PREFERENCES, {"infinite_health": True, "infinite_grip": True})
            output = io.StringIO()
            with (patch.dict("os.environ", {"SOTC_BUILD_CLANG": "1"}),
                  patch("recomp_cli.Library.for_launch", return_value=library),
                  patch.object(library, "validated_disc", return_value=identify_disc(boot.parent)),
                  patch.object(Pipeline, "helper", side_effect=AssertionError("cached game must not compile")),
                  patch("model.import_disc", side_effect=AssertionError("existing disc must not import twice")),
                  patch("gpu.prefer_windows_gpu"), patch("gpu.prefer_discrete_gpu"),
                  patch("model.subprocess.Popen", return_value=Mock(wait=Mock(return_value=0))) as play,
                  contextlib.redirect_stdout(output)):
                data_args = ["--data-dir", str(library.directory)]
                self.assertEqual(run(["--prepare", "--rom", str(rom), *data_args]), 0)
                play.assert_not_called()
                self.assertEqual(run(["--play", *data_args]), 0)
            self.assertIn("progress 0.05 ", output.getvalue())
            self.assertIn("progress 1 Ready to play", output.getvalue())
            self.assertEqual(play.call_args.args[0], [str(game), str(boot)])
            self.assertFalse(play.call_args.kwargs["start_new_session"])
            environment = play.call_args.kwargs["env"]
            self.assertEqual(environment["SOTC_INFINITE_HEALTH"], "1")
            self.assertEqual(environment["SOTC_INFINITE_GRIP"], "1")
            contents = graphics.config.read_text()
            self.assertIn("render_scale=2.500\n", contents)
            for line in ("fullscreen=0", "screen=3", "vsync=0", "volume=7", "language=2",
                         "campaign_language=2", "cap30=1", "dbg_frame_log=1"):
                self.assertIn(line + "\n", contents)
            self.assertEqual(game.read_bytes(), b"previously compiled fixture")

    def test_burst_credit_defaults_only_for_native_linux_guest_clock_streams(self):
        credit = "PS2X_AUDIO_STREAM_BURST_CREDIT"
        with tempfile.TemporaryDirectory() as folder, patch.dict("os.environ", {}, clear=True):
            root = Path(folder)
            library = Library(root / "data", root / "program")
            usa = root / BOOT
            self.assertNotIn(credit, library.game_environment())
            self.assertNotIn(credit, library.game_environment(boot=root / PAL_BOOT))
            with patch("model.sys.platform", "win32"):
                self.assertNotIn(credit, library.game_environment(boot=usa))
                with patch.dict("os.environ", {credit: "1"}):
                    self.assertEqual(library.game_environment(boot=usa)[credit], "1")
            with patch("model.sys.platform", "linux"):
                self.assertEqual(library.game_environment(boot=usa)[credit], "1")
                with patch.dict("os.environ", {credit: "0"}):
                    self.assertEqual(library.game_environment(boot=usa)[credit], "0")
                for key in ("PS2X_AUDIO_STREAM_GUEST_CLOCK", "PS2X_NATIVE_SG2", "PS2X_AUDIO_PULL"):
                    with self.subTest(key=key), patch.dict("os.environ", {key: "0"}):
                        self.assertNotIn(credit, library.game_environment(boot=usa))
                with patch.dict("os.environ", {"PS2X_SPU2_WAV": "capture.wav"}):
                    self.assertNotIn(credit, library.game_environment(boot=usa))
                    with patch.dict("os.environ", {"PS2X_AUDIO_PULL": "1"}):
                        self.assertEqual(library.game_environment(boot=usa)[credit], "1")

    def test_pal_and_usa_keep_distinct_cached_games(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            library = Library(root / "data", root / "program")
            atomic_json(library.program / "compiler/manifest.json", {"build_id": "kit", "link_inputs": []})
            self.bundled_clang(library.program)
            atomic_json(library.directory / PREFERENCES, {"infinite_health": True, "infinite_grip": True})
            games = []
            for name in (BOOT, PAL_BOOT):
                disc = root / name
                disc.mkdir()
                boot = disc / name
                boot.touch()
                (disc / "SYSTEM.CNF").write_text(f"BOOT2 = cdrom0:\\{name};1\n")
                compiler = Pipeline(library.program, library.directory, {}, boot_name=name)
                executable = compiler.work / "gamecore" / executable_name("game")
                executable.parent.mkdir(parents=True)
                executable.write_text(name)
                atomic_json(compiler.work / "complete.json",
                            {"sha256": hashlib.sha256(executable.read_bytes()).hexdigest()})
                library.state = {"disc": str(boot)}
                environment = library.game_environment(boot=boot)
                usa_only = "0" if name == PAL_BOOT else "1"
                self.assertEqual(environment["SOTC_NATIVE"], usa_only)
                self.assertEqual(environment["SOTC_INFINITE_HEALTH"], usa_only)
                self.assertEqual(environment["SOTC_INFINITE_GRIP"], usa_only)
                if name == PAL_BOOT:
                    self.assertEqual(environment.get("PS2X_GS_HW"), "1")
                with (patch.dict("os.environ", {"SOTC_BUILD_CLANG": "1"}),
                      patch.object(library, "validated_disc", return_value=identify_disc(disc)),
                      patch.object(Pipeline, "helper", side_effect=AssertionError("cached game must not compile"))):
                    self.assertEqual(library.prepare_game(), executable)
                games.append(executable)
            self.assertEqual(games[0].parents[1], library.directory / "builds/kit")
            self.assertNotEqual(games[0], games[1])
