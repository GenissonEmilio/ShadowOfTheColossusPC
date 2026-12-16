import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/desktop"))
from language import PREFERENCES, preferences
from graphics import Graphics
from model import Library, atomic_json


class CampaignLanguageTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.library = Library(self.root / "profile", self.root / "program")
        self.asset_root = self.root / "assets"
        self.asset_patch = self.asset_root / "campaign/pt-BR.xdelta"
        asset_override = patch("model.assets_directory", return_value=self.asset_root)
        asset_override.start()
        self.addCleanup(asset_override.stop)

    def select_disc(self, name):
        boot = self.library.directory / "discs" / name / name
        boot.parent.mkdir(parents=True, exist_ok=True)
        boot.touch()
        self.library.state = {"disc": str(boot)}
        return boot

    def save_languages(self, languages, interface="en"):
        atomic_json(self.library.directory / PREFERENCES,
                    {"language": interface, "campaign_languages": languages})

    def test_new_profile_uses_english_and_saved_language_takes_priority(self):
        with patch("locale.getlocale", return_value=("pt_BR", "UTF-8")):
            self.assertEqual(preferences(self.library.directory)["language"], "en")
            self.save_languages({}, interface="pt")
            self.assertEqual(preferences(self.library.directory)["language"], "pt")

    def test_linux_pal_does_not_use_experimental_native_vu1_by_default(self):
        with patch("model.sys.platform", "linux"), patch.dict(os.environ, {}, clear=True):
            pal = self.select_disc("SCES_533.26")
            self.assertEqual(self.library.game_environment(boot=pal)["PS2X_VU1_NATIVE"], "0")
            with patch.dict(os.environ, {"PS2X_VU1_NATIVE": "verify"}):
                self.assertEqual(self.library.game_environment(boot=pal)["PS2X_VU1_NATIVE"], "verify")
            usa = self.select_disc("SCUS_974.72")
            self.assertNotIn("PS2X_VU1_NATIVE", self.library.game_environment(boot=usa))

    def test_options_and_choice_are_specific_to_the_imported_edition(self):
        self.assertEqual(self.library.campaign_language_options(), {})
        self.save_languages({"SCUS-97472": "auto", "SCES-53326": "fr"}, interface="pt")
        self.select_disc("SCUS_974.72")
        self.assertEqual(set(self.library.campaign_language_options()), {"auto", "en"})
        self.assertEqual(self.library.campaign_language(), "en")
        self.asset_patch.parent.mkdir(parents=True)
        self.asset_patch.touch()
        self.assertEqual(set(self.library.campaign_language_options()), {"auto", "en", "pt-BR"})
        self.assertEqual(self.library.campaign_language(), "pt-BR")
        self.select_disc("SCES_533.26")
        self.assertEqual(set(self.library.campaign_language_options()),
                         {"original", "auto", "en", "fr", "es", "de", "it"})
        self.assertEqual(self.library.campaign_language(), "fr")
        self.save_languages({"SCES-53326": ["malformed"]})
        self.assertEqual(self.library.campaign_language(), "original")

    def test_ptbr_play_uses_integrated_patch_and_original_compilation(self):
        original = self.select_disc("SCUS_974.72")
        self.asset_patch.parent.mkdir(parents=True)
        self.asset_patch.touch()
        self.save_languages({"SCUS-97472": "pt-BR"})
        localized = self.library.portuguese_directory / original.name
        executable = self.root / "game"
        with (patch.object(self.library, "prepare_game", return_value=executable) as prepare,
              patch("campaign_locale.prepare_portuguese", return_value=localized) as localize,
              patch("gpu.prefer_discrete_gpu"),
              patch("gpu.prefer_windows_gpu"),
              patch("model.subprocess.Popen") as start):
            self.library.launch()
        prepare.assert_called_once()
        self.assertEqual(localize.call_args.args[:3],
                         (original.parent, localized.parent, self.asset_patch))
        self.assertEqual(start.call_args.args[0], [str(executable), str(localized)])
        environment = start.call_args.kwargs["env"]
        self.assertNotIn("SOTC_CAMPAIGN_PT_BR_BOOT", environment)
        self.assertEqual(Path(environment["PS2X_STATE_DIR"]).name, "pt-BR")
        self.assertEqual(Path(environment["PS2X_MEMCARD_DIR"]),
                         self.library.player_directory / "memcards")

    def test_pal_language_is_only_forwarded_for_play(self):
        original = self.select_disc("SCES_533.26")
        self.save_languages({"SCES-53326": "de"})
        with patch.dict(os.environ, {"SOTC_CAMPAIGN_PAL_LANGUAGE": "it"}):
            self.assertNotIn("SOTC_CAMPAIGN_PAL_LANGUAGE", self.library.game_environment())
        with (patch.object(self.library, "prepare_game", return_value=self.root / "game"),
              patch("campaign_locale.prepare_portuguese") as localize,
              patch("gpu.prefer_discrete_gpu"),
              patch("gpu.prefer_windows_gpu"),
              patch("model.subprocess.Popen") as start):
            self.library.launch()
        localize.assert_not_called()
        self.assertEqual(start.call_args.args[0][-1], str(original))
        environment = start.call_args.kwargs["env"]
        self.assertEqual(environment["SOTC_CAMPAIGN_PAL_LANGUAGE"], "de")
        self.assertEqual(Path(environment["PS2X_STATE_DIR"]).parts[-2:], ("SCES-53326", "de"))

    def test_external_english_choice_overrides_previous_portuguese_selection(self):
        original = self.select_disc("SCUS_974.72")
        self.asset_patch.parent.mkdir(parents=True)
        self.asset_patch.touch()
        self.save_languages({"SCUS-97472": "pt-BR"}, interface="pt")
        self.assertEqual(self.library.campaign_language(), "pt-BR")
        graphics = Graphics(self.library)
        graphics.config.parent.mkdir(parents=True)
        graphics.config.write_text("campaign_language = 2\nrender_scale=1.5\nlanguage=1\n")
        with (patch.object(self.library, "prepare_game", return_value=self.root / "game"),
              patch("campaign_locale.prepare_portuguese") as localize,
              patch("gpu.prefer_discrete_gpu"), patch("gpu.prefer_windows_gpu"),
              patch("model.subprocess.Popen") as start):
            self.library.launch()
        localize.assert_not_called()
        self.assertEqual(start.call_args.args[0][-1], str(original))
        environment = start.call_args.kwargs["env"]
        self.assertNotEqual(Path(environment["PS2X_STATE_DIR"]).name, "pt-BR")
        self.assertEqual(Path(environment["PS2X_MEMCARD_DIR"]), self.library.player_directory / "memcards")
        self.assertEqual(graphics.menu_language(), "1")
        self.assertEqual(graphics.settings()["render_scale"], "1.5")
        self.assertIn("campaignLanguage=en", (self.library.directory / "last-game.log").read_text())

    def test_shared_campaign_setting_preserves_pal_and_existing_preferences(self):
        self.select_disc("SCUS_974.72")
        self.asset_patch.parent.mkdir(parents=True)
        self.asset_patch.touch()
        self.save_languages({"SCUS-97472": "pt-BR", "SCES-53326": "fr"}, interface="en")
        graphics = Graphics(self.library)
        # Old 'choose at startup' and malformed values do not erase an explicit JSON selection.
        for value in ("0", "bad"):
            graphics._save_settings({"campaign_language": value}, ("campaign_language",))
            self.assertEqual(self.library.campaign_language(), "pt-BR")
        graphics.save_campaign_language("auto")
        self.assertEqual(self.library.campaign_language(), "en")
        graphics.save_campaign_language("pt-BR")
        self.assertEqual(self.library.campaign_language(), "pt-BR")
        self.select_disc("SCES_533.26")
        self.assertEqual(self.library.campaign_language(), "fr")

    def test_saving_usa_choice_uses_one_atomic_file_and_preserves_pal_preferences(self):
        self.select_disc("SCUS_974.72")
        self.save_languages({"SCUS-97472": "pt-BR", "SCES-53326": "fr"}, interface="pt")
        preferences_file = self.library.directory / PREFERENCES
        before = preferences_file.read_bytes()
        self.library.save_campaign_language("en")
        self.assertEqual(preferences_file.read_bytes(), before)
        self.assertEqual(Graphics(self.library).settings()["campaign_language"], "2")
        self.assertEqual(self.library.campaign_language(), "en")
        self.select_disc("SCES_533.26")
        self.library.save_campaign_language("es")
        self.assertEqual(self.library.campaign_language(), "es")
        self.select_disc("SCUS_974.72")
        self.assertEqual(self.library.campaign_language(), "en")

    def test_apply_settings_saves_host_and_disc_fields_together(self):
        self.select_disc("SCUS_974.72")
        self.save_languages({"SCES-53326": "fr"})
        graphics = Graphics(self.library)
        graphics.save_game_setting("render_scale", 2.25)
        self.library.apply_launcher_settings({"button_prompts": "xbox", "f1_language": "2",
                                              "volume": 6, "campaign_language": "en"})
        self.assertEqual(graphics.menu_language(), "2")
        self.assertEqual(graphics.campaign_language(), "en")
        self.assertEqual(graphics.game_settings()["volume"], 6)
        self.assertEqual(graphics.game_settings()["render_scale"], 2.25)
        self.assertEqual(preferences(self.library.directory)["button_prompts"], "xbox")
        self.select_disc("SCES_533.26")
        self.assertEqual(self.library.campaign_language(), "fr")
        self.library.apply_launcher_settings({"campaign_language": "es"})
        self.assertEqual(self.library.campaign_language(), "es")
        self.assertEqual(graphics.campaign_language(), "en")

    def test_apply_settings_rolls_back_launcher_preferences_on_game_write_failure(self):
        self.save_languages({}, interface="pt")
        path = self.library.directory / PREFERENCES
        old = path.read_bytes()
        with (patch.object(Graphics, "_save_settings", side_effect=OSError("unwritable config")),
              self.assertRaisesRegex(OSError, "unwritable config")):
            self.library.apply_launcher_settings({"button_prompts": "xbox", "volume": 6})
        self.assertEqual(path.read_bytes(), old)
        self.assertEqual(Graphics(self.library).game_settings()["volume"], 10)
