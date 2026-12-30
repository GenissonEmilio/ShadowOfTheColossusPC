import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools/desktop"))
from graphics import FRAME_GENERATION, Graphics
from gpu import amd_environment, amd_is_integrated, nvidia_environment, prefer_discrete_gpu, prefer_windows_gpu, switcheroo_environment
from model import BOOT, PAL_BOOT, PREFERENCES, Library, atomic_json
from texture_mods import TextureMods
from texture_pack_import import MissingTextureDumps, pcsx2_id
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools/linux"))
from compiler_key import compiler_key


class GraphicsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.folder = Path(self.temporary.name)
        self.library = Library(self.folder/"data",self.folder/"program")
        self.graphics = Graphics(self.library)

    def test_display_preserves_sound_and_renderer_settings(self):
        self.graphics.config.parent.mkdir(parents=True)
        self.graphics.config.write_text("volume=7\nexact_alpha=1\nrender_scale=2\nscreen=0\n")
        self.graphics.save_display(True,1)
        self.assertEqual(self.graphics.display(),(True,1))
        text = self.graphics.config.read_text()
        for expected in ("volume=7","exact_alpha=1","render_scale=2"):
            self.assertIn(expected,text)
        self.graphics.save_display(False,0)
        self.assertEqual(Graphics(self.library).display(),(False,0))

    def test_widescreen_round_trips_with_fullscreen_and_window_settings(self):
        self.assertEqual(self.graphics.display(), (True, 0))
        self.graphics.save_display(False, 3, window=4, fsr=True)
        graphics = Graphics(self.library)
        self.assertEqual(graphics.display(), (False, 3))
        self.assertEqual(graphics.upscaling(), (4, True))
        graphics.save_display(True, 3)
        self.assertEqual(graphics.display(), (True, 3))
        self.assertEqual(graphics.upscaling(), (4, True))

    def test_scan_mode_is_forwarded_on_desktop_launch(self):
        with patch.object(self.library, "prepare_game", return_value=self.folder / "game"), \
             patch("gpu.prefer_discrete_gpu"), patch("gpu.prefer_windows_gpu"), patch("model.subprocess.Popen") as launch, \
             patch.dict(os.environ, {"SOTC_PROGRESSIVE_SCAN": "1"}):
            for boot in (BOOT, PAL_BOOT):
                disc = self.folder / boot
                disc.touch()
                self.library.state["disc"] = str(disc)
                for mode, expected in (("game", None), ("progressive", "1"), ("interlaced", "0"), ("invalid", None)):
                    with self.subTest(boot=boot, mode=mode):
                        atomic_json(self.library.directory / PREFERENCES, {"scan_mode": mode, "language": "en"})
                        self.library.launch()
                        self.assertEqual(launch.call_args.kwargs["env"].get("SOTC_PROGRESSIVE_SCAN"), expected)

    def test_menu_language_round_trips_without_overwriting_video_settings(self):
        self.assertEqual(self.graphics.menu_language(), "0")
        self.graphics.save_display(False, 3)
        self.graphics.save_menu_language("2")
        reloaded = Graphics(self.library)
        self.assertEqual(reloaded.menu_language(), "2")
        self.assertEqual(reloaded.display(), (False, 3))
        reloaded.save_menu_language("unsupported")
        self.assertEqual(reloaded.menu_language(), "2")

    def test_quality_profile_replaces_overrides_but_preserves_other_settings(self):
        self.assertEqual(self.graphics.quality_profile(), "1")
        self.graphics.config.parent.mkdir(parents=True)
        self.graphics.config.write_text(
            "quality_preset=4\nrender_scale=2\nfxaa=0\nwater_detail=0\neffect_detail=2\n"
            "volume=7\nfullscreen=0\nscreen=2\nupscale_fsr=1\n")
        self.assertEqual(self.graphics.quality_profile(), "4")
        self.graphics.save_quality_profile("6")
        self.assertEqual(self.graphics.quality_profile(), "6")
        self.assertEqual(self.graphics.settings(), {
            "volume": "7", "fullscreen": "0", "screen": "2", "upscale_fsr": "1", "quality_preset": "6",
        })
        self.graphics.save_display(True, 1)
        self.assertEqual(self.graphics.quality_profile(), "6")

    def test_external_preset_replaces_custom_values(self):
        custom = "quality_preset = 4\nrender_scale=2\nmsaa=2\nvolume=7\n"
        self.graphics.config.parent.mkdir(parents=True, exist_ok=True)
        self.graphics.config.write_text(custom)
        self.graphics.normalize_external_settings()
        self.assertEqual(self.graphics.settings(),
                         {"quality_preset": "4", "render_scale": "2", "msaa": "2", "volume": "7"})
        self.graphics.config.write_text(custom.replace("= 4", "= 0"))
        self.graphics.normalize_external_settings()
        self.assertEqual(self.graphics.settings(), {"quality_preset": "0", "volume": "7"})

    def test_individual_quality_override_starts_from_the_selected_preset(self):
        self.graphics.save_quality_profile("6")
        self.graphics.save_game_setting("volume", 7)
        self.graphics.save_game_setting("render_scale", 2.25)
        self.assertEqual(self.graphics.quality_profile(), "4")
        current = self.graphics.game_settings()
        self.assertEqual((current["render_scale"], current["fxaa"], current["texture_filter"],
                          current["model_detail"], current["water_detail"], current["volume"]),
                         (2.25, 1, 5, 1, 1, 7))
        self.graphics.save_quality_profile("0")
        self.assertEqual(self.graphics.game_settings()["render_scale"], 0.5)
        self.assertEqual(self.graphics.game_settings()["volume"], 7)

    def test_f1_settings_are_read_without_disturbing_unrelated_fields(self):
        self.graphics.config.parent.mkdir(parents=True)
        self.graphics.config.write_text("cap30=1\nvolume=3\nfog_amount=0.65\nvsync=nan\ndbg_frame_log=1\n")
        current = self.graphics.game_settings()
        self.assertEqual((current["cap30"], current["volume"], current["fog_amount"], current["vsync"]),
                         (1, 3, 0.65, 1))
        for saved, shown in ((0, 0), (1, 2), (2, 2), (3, 3), (4, 4)):  # 1: 2x up to v1.2.45
            self.graphics.save_game_setting("frame_generation", saved)
            self.assertEqual(self.graphics.game_settings()["frame_generation"], shown)
            self.assertIn(shown, FRAME_GENERATION)
        self.assertEqual(self.graphics.settings()["dbg_frame_log"], "1")
        before = self.graphics.config.read_bytes()
        with self.assertRaises(ValueError):
            self.graphics.save_game_setting("volume", 11)
        self.assertEqual(self.graphics.config.read_bytes(), before)

    def test_invalid_shader_preserves_current_selection(self):
        self.library.directory.mkdir()
        self.graphics.shader_config.write_text('{"file":"previous.frag"}')
        previous = self.graphics.shader_config.read_bytes()
        for filename,data in (("bad.fx",b"test"),("large.frag",b"x"*262145),
                              ("binary.frag",b"\0"),("version.frag",b"#version 450\nvoid main(){}")):
            source=self.folder/filename; source.write_bytes(data)
            with self.subTest(filename=filename), self.assertRaises(ValueError):
                self.graphics.import_shader(source)
            self.assertEqual(self.graphics.shader_config.read_bytes(),previous)

    def test_gl_compiler_rejection_does_not_activate_shader(self):
        source=self.folder/"broken.frag";source.write_text("#version 330 core\ninvalid syntax")
        def rejected(args,**kwargs):
            Path(args[-1]).write_text('{"ok":false,"error":"compile failed"}')
            return type("Result",(),{"returncode":2})()
        with patch("graphics.subprocess.run",side_effect=rejected):
            with self.assertRaisesRegex(ValueError,"compile failed"):self.graphics.import_shader(source)
        self.assertIsNone(self.graphics.selected())
        self.assertFalse(self.graphics.shader_config.exists())

    def test_managed_shader_survives_original_removal_and_is_disableable(self):
        source=self.folder/"My shader.frag";source.write_text("#version 330 core\nvoid main(){}")
        def accepted(args,**kwargs):
            Path(args[-1]).write_text('{"ok":true}')
            return type("Result",(),{"returncode":0})()
        with patch("graphics.subprocess.run",side_effect=accepted):
            managed=self.graphics.import_shader(source)
        source.unlink()
        self.assertEqual(self.graphics.selected(),managed)
        self.assertEqual(self.library.game_environment()["SOTC_SHADER"],str(managed))
        self.graphics.clear();self.assertIsNone(self.graphics.selected())
        self.assertEqual(self.library.game_environment()["SOTC_SHADER"],"")

    def test_shader_state_cannot_escape_library(self):
        self.library.directory.mkdir()
        self.graphics.shader_config.write_text(json.dumps({"file":"../../outside.frag"}))
        self.assertIsNone(self.graphics.selected())

    def test_launch_prefers_discrete_gpu_with_switcheroo(self):
        gpus = [
            {"Default": True, "Discrete": False, "Environment": ["DRI_PRIME", "0"]},
            {"Default": False, "Discrete": True, "Environment": [
                "__NV_PRIME_RENDER_OFFLOAD", "1", "__GLX_VENDOR_LIBRARY_NAME", "nvidia",
                "VK_LOADER_DRIVERS_SELECT", "*nvidia*",
            ]},
        ]
        disc = self.folder / "SCUS_974.72"
        disc.touch()
        self.library.state["disc"] = str(disc)
        with patch.dict(os.environ, {}, clear=True), patch("gpu.switcheroo_gpus", return_value=gpus) as probe:
            self.assertNotIn("__NV_PRIME_RENDER_OFFLOAD", self.library.game_environment())
            probe.assert_not_called()
            with patch.object(self.library, "prepare_game", return_value=self.folder / "game"), patch("model.subprocess.Popen") as launch:
                self.library.launch()
        environment = launch.call_args.kwargs["env"]
        self.assertEqual(environment["__NV_PRIME_RENDER_OFFLOAD"], "1")
        self.assertEqual(environment["__GLX_VENDOR_LIBRARY_NAME"], "nvidia")
        self.assertNotIn("VK_LOADER_DRIVERS_SELECT", environment)
        probe.assert_called_once()

    def test_explicit_vulkan_launch_uses_tuned_defaults_and_keeps_overrides(self):
        disc = self.folder / "SCUS_974.72"
        disc.touch()
        self.library.state["disc"] = str(disc)
        options = ("SOTC_VULKAN_RENDER_WORKER", "SOTC_VULKAN_ALPHA_GROUPS", "SOTC_VULKAN_TEXTURE_SET_CACHE")
        with patch.dict(os.environ, {}, clear=True), patch("gpu.prefer_discrete_gpu"), patch("gpu.prefer_windows_gpu"), \
             patch.object(self.library, "prepare_game", return_value=self.folder / "game"), patch("model.subprocess.Popen") as launch:
            self.library.launch()
            self.assertTrue(all(option not in launch.call_args.kwargs["env"] for option in options))
            with patch.dict(os.environ, {"SOTC_GRAPHICS_API": "vulkan", options[0]: "0"}):
                self.library.launch()
            environment = launch.call_args.kwargs["env"]
            self.assertEqual([environment[option] for option in options], ["0", "1", "1"])
            self.assertEqual(environment["SOTC_SHADER"], "")
            self.assertNotIn("SOTC_VULKAN_PACING", environment)
            with patch.dict(os.environ, {"SOTC_GRAPHICS_API": "vulkan", "SOTC_VULKAN_ALPHA_PAIR": "0"}):
                self.library.launch()
            self.assertNotIn("SOTC_VULKAN_ALPHA_GROUPS", launch.call_args.kwargs["env"])
            with patch.dict(os.environ, {"SOTC_GRAPHICS_API": "vulkan"}), patch("model.WINDOWS", True):
                self.library.launch()
                self.assertEqual(launch.call_args.kwargs["env"]["SOTC_VULKAN_DRAW_ORDER"], "1")
                with patch.dict(os.environ, {"SOTC_VULKAN_DRAW_ORDER": "0"}):
                    self.library.launch()
                self.assertEqual(launch.call_args.kwargs["env"]["SOTC_VULKAN_DRAW_ORDER"], "0")
            with patch.dict(os.environ, {"SOTC_GRAPHICS_API": "vulkan"}), patch("model.WINDOWS", False):
                self.library.launch()
            self.assertNotIn("SOTC_VULKAN_DRAW_ORDER", launch.call_args.kwargs["env"])

    def test_mesa_discrete_and_legacy_switcheroo_selection(self):
        environment = ["DRI_PRIME", "pci-0000_03_00_0"]
        for flags in ({"Discrete": True}, {}):
            with self.subTest(flags=flags):
                self.assertEqual(switcheroo_environment([
                    {"Default": True, "Environment": ["DRI_PRIME", "0"]},
                    {"Default": False, "Environment": environment, **flags},
                ]), {"DRI_PRIME": "pci-0000_03_00_0"})

    def test_keeps_default_discrete_or_integrated_only(self):
        dedicated = {"Default": True, "Discrete": True, "Environment": ["DRI_PRIME", "pci-0000_03_00_0"]}
        integrated = {"Default": False, "Discrete": False, "Environment": ["DRI_PRIME", "0"]}
        self.assertEqual(switcheroo_environment([dedicated, integrated]), {})
        self.assertEqual(switcheroo_environment([integrated]), {})

    def test_explicit_gpu_choice_is_kept(self):
        for environment in ({"DRI_PRIME": "0"}, {"__NV_PRIME_RENDER_OFFLOAD": "0"}, {"LIBGL_ALWAYS_SOFTWARE": "1"}):
            with self.subTest(environment=environment), patch("gpu.switcheroo_gpus") as probe:
                original = environment.copy()
                prefer_discrete_gpu(environment)
                self.assertEqual(environment, original)
                probe.assert_not_called()

    def test_windows_gpu_preference_targets_game_and_preserves_existing_choice(self):
        from unittest.mock import MagicMock

        registry = MagicMock()
        handle = registry.CreateKeyEx.return_value.__enter__.return_value
        game = self.folder / "builds" / "gamecore" / "game.exe"
        with patch.dict(sys.modules, {"winreg": registry}):
            for mode, description in ((0, "system default"), (1, "power saving"), (2, "high performance")):
                with self.subTest(mode=mode):
                    registry.QueryValueEx.return_value = (f"AutoHDREnable=0;GpuPreference={mode};", registry.REG_SZ)
                    self.assertEqual(prefer_windows_gpu(game),
                                     f"kept existing Windows preference for game.exe ({description})")
            registry.QueryValueEx.return_value = ("gpupreference=3;", registry.REG_SZ)
            self.assertEqual(prefer_windows_gpu(game), "kept existing Windows preference for game.exe")
            registry.QueryValueEx.return_value = (b"opaque settings", registry.REG_BINARY)
            self.assertEqual(prefer_windows_gpu(game), "kept existing Windows graphics settings for game.exe")
            registry.SetValueEx.assert_not_called()
            registry.QueryValueEx.side_effect = FileNotFoundError
            self.assertIn("high performance", prefer_windows_gpu(game))
        registry.SetValueEx.assert_called_once_with(handle, str(game.resolve()), 0,
                                                     registry.REG_SZ, "GpuPreference=2;")

    def test_windows_gpu_preference_preserves_unrelated_graphics_settings(self):
        from unittest.mock import MagicMock

        registry = MagicMock()
        handle = registry.CreateKeyEx.return_value.__enter__.return_value
        game = self.folder / "builds" / "gamecore" / "game.exe"
        with patch.dict(sys.modules, {"winreg": registry}):
            for value in ("SwapEffectUpgradeEnable=0;AutoHDREnable=0", "SwapEffectUpgradeEnable=0;AutoHDREnable=0;"):
                with self.subTest(value=value):
                    registry.SetValueEx.reset_mock()
                    registry.QueryValueEx.return_value = (value, registry.REG_SZ)
                    self.assertEqual(prefer_windows_gpu(game), "requested high performance for game.exe")
                    registry.SetValueEx.assert_called_once_with(
                        handle, str(game.resolve()), 0, registry.REG_SZ,
                        "SwapEffectUpgradeEnable=0;AutoHDREnable=0;GpuPreference=2;")

    def test_windows_gpu_preference_failure_allows_game_start(self):
        from unittest.mock import MagicMock

        registry = MagicMock()
        registry.CreateKeyEx.side_effect = PermissionError(13, "Access denied")
        with patch.dict(sys.modules, {"winreg": registry}):
            self.assertIn("unavailable", prefer_windows_gpu(self.folder / "game.exe"))

    def test_windows_gpu_preference_is_written_before_the_game_starts(self):
        from unittest.mock import MagicMock

        disc = self.folder / "SCUS_974.72"
        disc.touch()
        self.library.state["disc"] = str(disc)
        game = self.folder / "builds" / "gamecore" / "game.exe"
        registry = MagicMock()
        handle = registry.CreateKeyEx.return_value.__enter__.return_value
        registry.QueryValueEx.return_value = ("AutoHDREnable=0;", registry.REG_SZ)

        def start(args, **kwargs):
            registry.SetValueEx.assert_called_once_with(
                handle, str(game.resolve()), 0, registry.REG_SZ, "AutoHDREnable=0;GpuPreference=2;")
            self.assertEqual(args, [str(game), str(disc)])
            self.assertIn("[gpu] requested high performance for game.exe",
                          (self.library.directory / "last-game.log").read_text(encoding="utf-8"))

        with (patch("model.WINDOWS", True), patch.dict(sys.modules, {"winreg": registry}),
              patch.object(self.library, "campaign_language", return_value="en"),
              patch.object(self.library, "prepare_game", return_value=game),
              patch("model.subprocess.Popen", side_effect=start) as launch):
            self.library.launch()
        launch.assert_called_once()

    def test_nvidia_fallback_requires_secondary_render_device(self):
        drm = self.folder / "drm"
        sys_device = self.folder / "0000:01:00.0"
        sys_device.mkdir()
        (drm / "renderD129").mkdir(parents=True)
        (drm / "renderD129/device").symlink_to(sys_device)
        (sys_device / "vendor").write_text("0x10de\n")
        (sys_device / "boot_vga").write_text("0\n")
        driver = self.folder / "nvidia"
        driver.mkdir()
        (sys_device / "driver").symlink_to(driver)
        self.assertEqual(nvidia_environment(drm), {})
        (drm / "renderD128").mkdir()
        self.assertEqual(nvidia_environment(drm), {
            "__NV_PRIME_RENDER_OFFLOAD": "1", "__GLX_VENDOR_LIBRARY_NAME": "nvidia",
        })
        (sys_device / "boot_vga").write_text("1\n")
        self.assertEqual(nvidia_environment(drm), {})

    def test_amd_hybrid_fallback_uses_driver_reported_discrete_adapter(self):
        drm = self.folder / "drm"
        nodes = self.folder / "dev"
        driver = self.folder / "amdgpu"
        driver.mkdir()

        def adapter(render, slot, boot):
            target = self.folder / slot
            target.mkdir()
            (drm / render).mkdir(parents=True)
            (drm / render / "device").symlink_to(target)
            (target / "vendor").write_text("0x1002\n")
            (target / "boot_vga").write_text(f"{boot}\n")
            (target / "driver").symlink_to(driver)

        adapter("renderD128", "0000:04:00.0", 1)
        adapter("renderD129", "0000:01:00.0", 0)
        for results, expected in (
            ([True, False], {"DRI_PRIME": "pci-0000_01_00_0"}),
            ([True, True], {}),
            ([True, None], {}),
            ([None], {}),
            ([False], {}),
        ):
            with self.subTest(results=results), patch("gpu.amd_is_integrated", side_effect=results):
                self.assertEqual(amd_environment(drm, nodes), expected)

    def test_amd_kernel_query_distinguishes_fusion_flag_from_other_flags(self):
        import ctypes
        import struct

        node = self.folder / "renderD129"
        node.touch()
        for flags, integrated in ((0x03, True), (0x02, False)):
            def reply(device, command, request):
                self.assertEqual(command, 0x40206445)
                pointer, size, query = struct.unpack("=QII16x", request)
                self.assertEqual((size, query), (144, 0x16))
                result = (ctypes.c_char * size).from_address(pointer)
                struct.pack_into("=I", result, 0, 0x67FF)
                struct.pack_into("=Q", result, 136, flags)

            with self.subTest(flags=flags), patch("fcntl.ioctl", side_effect=reply):
                self.assertIs(amd_is_integrated(node), integrated)
        with patch("fcntl.ioctl", side_effect=PermissionError):
            self.assertIsNone(amd_is_integrated(node))

    def test_amd_fallback_respects_switcheroo_and_nvidia(self):
        with patch("gpu.switcheroo_gpus") as switcheroo, patch("gpu.nvidia_environment") as nvidia, \
                patch("gpu.amd_environment", return_value={"DRI_PRIME": "pci-0000_01_00_0"}) as amd:
            switcheroo.return_value = []
            environment = {}
            prefer_discrete_gpu(environment)
            self.assertEqual(environment, {})
            nvidia.assert_not_called()
            amd.assert_not_called()

            switcheroo.return_value = None
            nvidia.return_value = {"__NV_PRIME_RENDER_OFFLOAD": "1"}
            prefer_discrete_gpu(environment)
            self.assertEqual(environment, nvidia.return_value)
            amd.assert_not_called()

            environment = {}
            nvidia.return_value = {}
            prefer_discrete_gpu(environment)
            self.assertEqual(environment, amd.return_value)

    def test_texture_mod_selection_is_atomic_and_deactivates_without_deleting_files(self):
        mods = TextureMods(self.library)
        pack = self.folder.resolve() / "HD textures"
        pack.mkdir()
        image = pack / "0400123456789abc.png"
        # Header metadata is checked during selection and the native decoder checks the PNG.
        image.write_bytes(b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR" + b"\x00\x00\x00\x02" * 2 + bytes(16))
        mods.set_pack(pack)
        mods.set_export(True)
        self.assertEqual(mods.environment(), {
            "SOTC_TEXTURE_MOD_DIR": str(pack), "SOTC_TEXTURE_MOD_MAP": "", "SOTC_TEXTURE_MOD_ALPHA": "",
            "SOTC_TEXTURE_EXPORT_DIR": str(mods.exports),
        })
        self.assertTrue(mods.exports.is_dir())
        with self.assertRaises(ValueError):
            mods.set_pack(self.folder)
        self.assertEqual(mods.preferences(), (pack, True))
        mods.set_pack(None)
        self.assertEqual(mods.preferences(), (None, True))
        self.assertTrue(image.is_file())
        mods.set_export(False)
        self.assertEqual(mods.environment()["SOTC_TEXTURE_EXPORT_DIR"], "")

    def test_texture_pack_accepts_native_dds_and_explains_invalid_folders(self):
        mods = TextureMods(self.library)
        pack = self.folder.resolve() / "Texturas em São Paulo"
        pack.mkdir()
        header = bytearray(128)
        header[:4] = b"DDS "
        struct.pack_into("<7I", header, 4, 124, 0x81007, 4, 4, 8, 0, 1)
        struct.pack_into("<II4s", header, 76, 32, 4, b"DXT1")
        pixels = bytes(8)
        path = pack / "0400123456789abc.dds"
        path.write_bytes(header + pixels)
        mods.set_pack(pack)
        self.assertEqual(mods.preferences(), (pack, False))

        incompatible = self.folder / "PCSX2"
        incompatible.mkdir()
        (incompatible / "123456789abcdef-876543210fedcba-0000100a.dds").write_bytes(header + pixels)
        with self.assertRaisesRegex(ValueError, "PCSX2"):
            mods.set_pack(incompatible)
        invalid = incompatible / path.name
        invalid.write_bytes(header + pixels[:-1])
        with self.assertRaisesRegex(ValueError, "BC1"):
            mods.set_pack(incompatible)
        header[84:88] = b"DX10"
        dx10 = struct.pack("<5I", 77, 3, 0, 1, 1)
        invalid.write_bytes(header + dx10 + bytes(16))
        mods.set_pack(incompatible)
        self.assertEqual(mods.preferences(), (incompatible.resolve(), False))
        invalid.write_bytes(header + struct.pack("<5I", 98, 3, 0, 1, 1) + bytes([64]) + bytes(15))
        mods.set_pack(incompatible)
        invalid.write_bytes(header + struct.pack("<5I", 95, 3, 0, 1, 1) + bytes(16))
        with self.assertRaisesRegex(ValueError, "BC1"):
            mods.set_pack(incompatible)
        self.assertEqual(mods.preferences(), (incompatible.resolve(), False))

    def test_texture_launch_distinguishes_selected_pack_from_eligible_edition(self):
        mods = TextureMods(self.library)
        pack = self.folder.resolve() / "exported"
        pack.mkdir()
        (pack / "0400123456789abc.png").write_bytes(
            b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR" + b"\x00\x00\x00\x02" * 2 + bytes(16)
        )
        mods.set_pack(pack)
        mods.set_export(True)
        with patch("gpu.prefer_windows_gpu"), patch("gpu.prefer_discrete_gpu"), \
             patch.object(self.library, "prepare_game", return_value=self.folder / "game"), \
             patch("model.subprocess.Popen") as launch:
            for name, eligible in ((BOOT, True), (PAL_BOOT, False), (BOOT, True)):
                boot = self.folder / name
                boot.touch()
                self.library.state["disc"] = str(boot)
                self.library.launch()
                environment = launch.call_args.kwargs["env"]
                self.assertEqual(environment["SOTC_TEXTURE_MOD_DIR"], str(pack) if eligible else "")
                self.assertEqual(environment["SOTC_TEXTURE_EXPORT_DIR"], str(mods.exports) if eligible else "")
                log = (self.library.directory / "last-game.log").read_text(encoding="utf-8")
                self.assertIn(f"textureModsEligible={int(eligible)} texturePackConfigured=1 "
                              f"texturePackSearchEnabled={int(eligible)}", log)
                self.assertEqual(mods.preferences(), (pack, True))

    @staticmethod
    def write_texture_png(path, alpha, color=40, width=2, height=2):
        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        rows = (b"\0" + bytes((color, 80, 160, alpha)) * width) * height
        header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                         + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

    def test_pcsx2_names_keep_palette_and_regions_distinct(self):
        self.assertEqual(pcsx2_id("abcd-1234-r0x32-00004194-mip2.PNG"), (0xabcd, 0x1234, (0, 32), 0x194, 2))
        self.assertEqual(pcsx2_id("abcd-rfea1-00000200.dds"), (0xabcd, None, 0xfea1, 0x200, 0))
        self.assertEqual(pcsx2_id("abcd-00000200.DDS"), (0xabcd, None, None, 0x200, 0))
        for invalid in ("abcd-r0x0-00000200.png", "abcd-r9999x1-00000200.png",
                        "abcd-12-00000200-mipA.png", "wrong-00000200.png", "abcd.png"):
            self.assertIsNone(pcsx2_id(invalid))

    def test_pcsx2_matches_original_pixels_and_reuses_adapter(self):
        mods = TextureMods(self.library)
        pack = self.folder / "Pacote extraído" / "Texturas HQ"
        original = pack / "SCUS-97472" / "dumps"
        replacement = pack / "SCUS-97472" / "replacements" / "Cenário"
        original.mkdir(parents=True)
        replacement.mkdir(parents=True)
        mods.set_export(True)
        pc_name = "abcd-1234-r2x2-00000114"
        self.write_texture_png(original / f"{pc_name}.png", 64)
        self.write_texture_png(replacement / f"{pc_name}.PNG", 96, color=200, width=4, height=4)
        self.write_texture_png(replacement / "babe-00000214.PNG", 32)
        self.write_texture_png(replacement / f"{pc_name}-mip1.png", 64)
        self.write_texture_png(mods.exports / "0400123456789abc.png", 128)
        mods.set_pack(pack.parent)
        environment = mods.environment()
        report = mods.state()["cache"]["report"]
        self.assertEqual(report, dict(matched=1, unmatched=1, ambiguous=0, ignored=1))
        self.assertEqual(environment["SOTC_TEXTURE_MOD_ALPHA"], "gs")
        table = Path(environment["SOTC_TEXTURE_MOD_MAP"])
        self.assertIn(f"0400123456789abc\tTexturas HQ/SCUS-97472/replacements/Cenário/{pc_name}.PNG", table.read_text(encoding="utf-8"))
        self.assertEqual(mods.environment(supported=False)["SOTC_TEXTURE_MOD_MAP"], "")
        self.assertEqual(TextureMods(self.library).environment(), environment)
        with patch("texture_pack_import.exact_pixels", side_effect=AssertionError("valid cache was not reused")):
            mods.set_pack(pack.parent)

        self.write_texture_png(mods.exports / "0400123456789abd.png", 128)
        with self.assertRaisesRegex(ValueError, "1 (ambíguas|ambiguous)"):
            mods.set_pack(pack.parent)
        self.assertEqual(mods.environment(), environment)
        table.unlink()
        self.assertEqual(mods.environment()["SOTC_TEXTURE_MOD_DIR"], "")
        (mods.exports / "0400123456789abd.png").unlink()
        mods.set_pack(pack.parent)
        mods.set_pack(None)
        self.assertEqual(mods.environment()["SOTC_TEXTURE_MOD_MAP"], "")
        self.assertTrue((replacement / f"{pc_name}.PNG").is_file())

    def test_pcsx2_rejects_wrong_region_and_accepts_separate_dumps(self):
        mods = TextureMods(self.library)
        wrong = self.folder / "SCES-53326" / "replacements"
        right = self.folder / "SCUS-97472" / "replacements"
        separate = self.folder / "Capturas originais"
        for path in (wrong, right, separate, mods.exports):
            path.mkdir(parents=True)
        title = "abcd-00000200.png"
        for path in (wrong, right, separate):
            self.write_texture_png(path / title, 64)
        self.write_texture_png(mods.exports / "0400123456789abc.png", 128)
        with self.assertRaisesRegex(ValueError, "outra edição|different game edition"):
            mods.set_pack(wrong)
        with self.assertRaises(MissingTextureDumps):
            mods.set_pack(right)
        mods.set_pack(right, pcsx2_dumps=separate)
        self.assertEqual(mods.state()["cache"]["report"]["matched"], 1)

    def test_exported_pcsx2_map_loads_on_a_fresh_profile_without_dumps(self):
        mods = TextureMods(self.library)
        pack = self.folder / "Original" / "SCUS-97472"
        replacements = pack / "replacements" / "Cenário"
        originals = self.folder / "Original PNGs"
        for folder in (replacements, originals, mods.exports):
            folder.mkdir(parents=True)
        stem = "abcd-1234-00000114"
        native_id = "0400123456789abc"
        self.write_texture_png(originals / f"{stem}.png", 64)
        self.write_texture_png(mods.exports / f"{native_id}.png", 128)
        self.write_texture_png(replacements / f"{stem}.PNG", 96, color=200, width=4, height=4)
        dds = bytearray(128 + 8)
        dds[:4] = b"DDS "
        struct.pack_into("<7I", dds, 4, 124, 0x81007, 4, 4, 8, 0, 1)
        struct.pack_into("<II4s", dds, 76, 32, 4, b"DXT1")
        (replacements / f"{stem}.dds").write_bytes(dds)
        self.write_texture_png(replacements / "babe-00000214.png", 32)
        mods.set_pack(pack, pcsx2_dumps=originals)

        other_pack = self.folder / "Other computer" / "SCUS-97472"
        shutil.copytree(pack, other_pack)
        destination = other_pack / "texture-map.json"
        mods.export_map(destination)
        document = json.loads(destination.read_text(encoding="utf-8"))
        self.assertEqual(document, {"version": 2, "serial": "SCUS-97472", "alpha": "gs", "textures": {
            native_id: [f"replacements/Cenário/{stem}.PNG", f"replacements/Cenário/{stem}.dds"],
        }})
        with patch("texture_mods.MAX_MAP_BYTES", destination.stat().st_size - 1):
            with self.assertRaisesRegex(ValueError, "grande demais|too large"):
                mods.export_map(destination)
        source_table = Path(mods.environment()["SOTC_TEXTURE_MOD_MAP"])
        other_library = Library(self.folder / "fresh-profile", self.folder / "program")
        other_mods = TextureMods(other_library)
        self.assertFalse(other_mods.exports.exists())
        self.assertFalse((other_pack / "dumps").exists())
        other_mods.set_pack(other_pack)
        environment = other_mods.environment()
        self.assertEqual(environment["SOTC_TEXTURE_MOD_ALPHA"], "gs")
        self.assertEqual(environment["SOTC_TEXTURE_MOD_DIR"], str(other_pack.resolve()))
        self.assertEqual(Path(environment["SOTC_TEXTURE_MOD_MAP"]).read_bytes(), source_table.read_bytes())

        document["alpha"] = "invalid"
        destination.write_text(json.dumps(document), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "transparência|transparency"):
            other_mods.set_pack(other_pack)
        self.assertEqual(other_mods.environment(), environment)

        source_table.write_bytes(source_table.read_bytes() + b"\n")
        with self.assertRaisesRegex(ValueError, "indisponível|unavailable"):
            mods.export_map(destination)
        self.assertEqual(json.loads(destination.read_text(encoding="utf-8")), document)

    def test_pcsx2_cache_detects_texture_changes_with_preserved_metadata(self):
        mods = TextureMods(self.library)
        pack = self.folder / "SCUS-97472"
        name = "abcd-1234-r2x2-00000114.png"
        replacement = pack / "replacements" / name
        dump = pack / "dumps" / name
        first = mods.exports / "0400123456789abc.png"
        second = mods.exports / "0400123456789abd.png"
        for folder in (replacement.parent, dump.parent, mods.exports):
            folder.mkdir(parents=True)
        self.write_texture_png(replacement, 64, color=200, width=4, height=4)
        self.write_texture_png(dump, 64, color=20)
        self.write_texture_png(first, 128, color=20)
        self.write_texture_png(second, 128, color=50)
        mods.set_pack(pack)
        self.assertIn(first.stem, mods.map_path(mods.state()["cache"]).read_text())

        def rewrite_png(path, *args, **kwargs):
            metadata = path.stat()
            original = path.read_bytes()
            self.write_texture_png(path, *args, **kwargs)
            self.assertNotEqual(path.read_bytes(), original)
            os.utime(path, ns=(metadata.st_atime_ns, metadata.st_mtime_ns))
            self.assertEqual(path.stat().st_size, metadata.st_size)
            self.assertEqual(path.stat().st_mtime_ns, metadata.st_mtime_ns)

        rewrite_png(dump, 64, color=50)
        mods.set_pack(pack)
        cache = mods.state()["cache"]
        self.assertEqual(mods.map_path(cache).read_text().splitlines()[1], f"{second.stem}\treplacements/{name}")

        rewrite_png(second, 128, color=20)
        with self.assertRaisesRegex(ValueError, "1 (sem correspondência|unmatched)"):
            mods.set_pack(pack)
        self.assertEqual(mods.state()["cache"], cache)
        rewrite_png(second, 128, color=50)

        rewrite_png(replacement, 64, color=40, width=4, height=4)
        with patch("texture_pack_import.exact_pixels", side_effect=AssertionError("replacement pixels affect cache")):
            mods.set_pack(pack)
        rewrite_png(replacement, 64, color=40, width=8, height=4)
        with self.assertRaisesRegex(ValueError, "1 (ignoradas|skipped)"):
            mods.set_pack(pack)

    def test_external_pack_manifest_maps_arbitrary_file_names(self):
        mods = TextureMods(self.library)
        pack = self.folder / "Texturas externas"
        art = pack / "Arte original"
        art.mkdir(parents=True)
        self.write_texture_png(art / "Pedra.png", 64)
        (pack / "texture-map.json").write_text(json.dumps({"version": 1, "serial": "SCUS-97472", "textures": {
            "0400123456789abc": "Arte original/Pedra.png",
            "0400123456789abd": "../outside.png",
        }}))
        mods.set_pack(pack)
        environment = mods.environment()
        self.assertEqual(environment["SOTC_TEXTURE_MOD_ALPHA"], "")
        self.assertEqual(mods.state()["cache"]["report"]["ignored"], 1)
        table = Path(environment["SOTC_TEXTURE_MOD_MAP"])
        self.assertEqual(table.read_text(), "SOTC_TEXTURE_MAP_V1\n0400123456789abc\tArte original/Pedra.png\n")

    def test_gui_update_keeps_cache_but_runtime_and_pipeline_changes_invalidate_it(self):
        root=self.folder/"compiler"
        gui=root/"source/tools/desktop/main.py"; gui.parent.mkdir(parents=True)
        gui.write_text("interface v1")
        runtime=root/"lib/libps2_runtime.a";runtime.parent.mkdir();runtime.write_bytes(b"runtime v1")
        previous=compiler_key(root)
        gui.write_text("interface v2")
        docs=root/"source/docs/SHADERS.md";docs.parent.mkdir(parents=True)
        docs.write_text("Shader documentation")
        self.assertEqual(compiler_key(root),previous)
        runtime.write_bytes(b"runtime v2")
        self.assertNotEqual(compiler_key(root),previous)
        previous=compiler_key(root)
        (gui.parent/"pipeline.py").write_text("updated ABI and compiler flags")
        self.assertNotEqual(compiler_key(root),previous)

if __name__=="__main__":unittest.main()
