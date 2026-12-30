"""Shared display preferences and local, GPU-validated GLSL imports."""
from __future__ import annotations
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import tempfile
from typing import NamedTuple
from language import translate as tr

WINDOW_RESOLUTIONS = (
    (640, 480), (800, 600), (1024, 720), (1280, 720),
    (1600, 900), (1920, 1080), (2560, 1440), (3840, 2160),
)
SCREEN_MODE_COUNT = 4  # matches hostmenu::ScreenMode

# IDs are persisted by native_renderer::Tuning. Keep the older IDs readable.
GRAPHICS_PROFILES = (
    ("0", "Baixo"), ("1", "Original"), ("5", "Equilibrado"), ("6", "Aprimorado"), ("7", "Ultra"),
)
LEGACY_PROFILES = (("2", "Alto (legado)"), ("3", "Ultra (legado)"))
QUALITY_KEYS = {
    "quality_preset", "render_scale", "msaa", "fxaa", "texture_filter", "model_detail", "water_detail", "effect_detail",
}
# Match the desktop presets in native_renderer.cpp. Individual F1 quality
# changes store the effective values together with the Custom preset ID.
QUALITY_VALUES = ("render_scale", "msaa", "texture_filter", "model_detail", "water_detail", "fxaa")
DESKTOP_PRESETS = {
    "0": (0.5, 0, 1, 0, 0, 0),
    "1": (1, 0, 2, 0, 0, 0),
    "2": (3, 0, 2, 0, 0, 0),
    "3": (4, 2, 6, 2, 0, 0),
    "5": (1.5, 0, 4, 0, 0, 1),
    "6": (2.5, 0, 5, 1, 1, 1),
    "7": (4, 0, 6, 2, 2, 1),
}
# Frames shown for each one the game draws. Up to v1.2.45, 1 meant 2x.
FRAME_GENERATION = {0: "Desabilitado", 2: "2×", 3: "3×", 4: "4×"}
GAME_SETTINGS = {
    "vsync": (1, 0, 1), "exact_alpha": (1, 0, 1),
    "frame_generation": (0, 0, 4), "cap30": (0, 0, 1), "volume": (10, 0, 10),
    "render_scale": (1, 0.5, 8), "msaa": (0, 0, 3), "texture_filter": (2, 0, 6),
    "model_detail": (0, 0, 2), "water_detail": (0, 0, 2), "fxaa": (0, 0, 1),
    "bloom": (1, 0, 1), "bloom_strength": (1, 0, 2), "bloom_rounds": (1, 1, 6),
    "bloom_spread": (1, 0, 4), "vertex_fog": (1, 0, 1), "smooth_fog": (1, 0, 1), "fog_amount": (0.55, 0, 2),
    "zfog": (1, 0, 1), "glow": (1, 0, 1), "dof": (1, 0, 1), "shadows": (1, 0, 1),
    "particles": (1, 0, 1), "screen_blur": (1, 0, 1), "feedback": (1, 0, 1),
    "reflections": (1, 0, 1), "refraction": (1, 0, 1),
}
# Matches the Automatic, Portuguese and English values used by the F1 menu.
MENU_LANGUAGES = {"0": "Automático", "1": "Português", "2": "English"}
RECOMP_SETTINGS_KEYS = ("fullscreen", "screen", "window_resolution", "quality_preset", "vsync", "upscale_fsr",
                        "show_fps", "cap30", "dbg_frame_log", "volume", "language", "campaign_language")
USA_CAMPAIGN_LANGUAGES = {"1": "auto", "2": "en", "3": "pt-BR"}


VULKAN_FALLBACK = "Vulkan indisponível nesta sessão. O jogo iniciou com OpenGL."


class GameGraphics(NamedTuple):
    requested: str | None = None
    active: str | None = None
    fallback: bool = False


class Graphics:
    def __init__(self, library):
        self.library = library
        self.config = library.player_directory / "celosia_settings.cfg"
        self.shader_config = library.directory / "shader.json"

    def last_game_api(self):
        try:
            with (self.library.directory / "last-game.log").open(encoding="utf-8", errors="replace") as log:
                # The runtime reports its API during initialization. Keep repeated reads bounded.
                startup = log.read(128 * 1024)
        except OSError:
            return GameGraphics()
        requested = re.search(r"^\[launcher\] (?:.* )?graphicsApiRequested=(auto|opengl|vulkan)$", startup, re.M)
        active = re.search(r"^\[graphics\] active=(opengl|vulkan)(?=\s|$)", startup, re.M)
        fallback = bool(active and active[1] == "opengl" and re.search(
            r"^\[graphics\] Vulkan .*; using OpenGL", startup[:active.start()], re.M))
        return GameGraphics(requested[1] if requested else None, active[1] if active else None, fallback)

    def settings(self):
        values = {}
        try:
            for line in self.config.read_text(encoding="utf-8").splitlines():
                key, separator, value = line.partition("=")
                if separator:
                    values[key.strip()] = value.strip()
        except OSError:
            pass
        return values

    def display(self):
        values = self.settings()
        mode = values.get("screen", "0")
        modes = tuple(str(index) for index in range(SCREEN_MODE_COUNT))
        return values.get("fullscreen", "1") == "1", int(mode) if mode in modes else 0

    def upscaling(self):
        values = self.settings()
        modes = tuple(str(index) for index in range(len(WINDOW_RESOLUTIONS) + 1))
        window = values.get("window_resolution", "0")
        return int(window) if window in modes else 0, values.get("upscale_fsr") == "1"

    def fps_enabled(self):
        return self.settings().get("show_fps", "1") == "1"

    def save_fps(self, enabled):
        self._save_settings({"show_fps": int(bool(enabled))}, ("show_fps",))

    def menu_language(self):
        language = self.settings().get("language")
        return language if language in MENU_LANGUAGES else "0"

    def save_menu_language(self, language):
        if language in MENU_LANGUAGES:
            self._save_settings({"language": language}, ("language",))

    def campaign_language(self):
        return USA_CAMPAIGN_LANGUAGES.get(self.settings().get("campaign_language"))

    def save_campaign_language(self, language):
        choice = next((key for key, value in USA_CAMPAIGN_LANGUAGES.items() if value == language), None)
        if choice is not None:
            self._save_settings({"campaign_language": choice}, ("campaign_language",))

    def save_launcher_settings(self, *, f1_language=None, volume=None, campaign_language=None):
        values = {}
        if f1_language is not None:
            if f1_language not in MENU_LANGUAGES:
                raise ValueError("Unsupported F1 language")
            values["language"] = f1_language
        if volume is not None:
            if type(volume) is not int or not 0 <= volume <= 10:
                raise ValueError("Invalid game volume")
            values["volume"] = volume
        if campaign_language is not None:
            choice = next((key for key, value in USA_CAMPAIGN_LANGUAGES.items()
                           if value == campaign_language), None)
            if choice is None:
                raise ValueError("Unsupported USA campaign language")
            values["campaign_language"] = choice
        if values:
            self._save_settings(values, values)

    def quality_profile(self):
        values = self.settings()
        profile = values.get("quality_preset")
        if profile in dict(GRAPHICS_PROFILES + LEGACY_PROFILES):
            return profile
        return "4" if QUALITY_KEYS.intersection(values) else "1"

    def save_quality_profile(self, profile):
        if profile in dict(GRAPHICS_PROFILES + LEGACY_PROFILES):
            # The runtime applies the selected preset, then does individual overrides.
            self._save_settings({"quality_preset": profile}, QUALITY_KEYS)

    def game_settings(self):
        stored = self.settings()
        preset = DESKTOP_PRESETS.get(stored.get("quality_preset"), DESKTOP_PRESETS["1"])
        quality_defaults = dict(zip(QUALITY_VALUES, preset))
        result = {}
        for key, (default, lower, upper) in GAME_SETTINGS.items():
            value = stored.get(key, quality_defaults.get(key, default))
            try:
                value = float(value)
            except (TypeError, ValueError):
                value = float("nan")
            if math.isfinite(value):
                result[key] = max(lower, min(upper, value))
            else:
                result[key] = quality_defaults.get(key, default)
        generation = round(result["frame_generation"])
        result["frame_generation"] = 2 if generation == 1 else generation
        return result

    def save_game_setting(self, key, value):
        _, lower, upper = GAME_SETTINGS[key]
        if not math.isfinite(value) or not lower <= value <= upper:
            raise ValueError(f"Invalid game setting {key}: {value}")
        if key in QUALITY_VALUES:
            current = self.game_settings()
            quality = {name: current[name] for name in QUALITY_VALUES}
            quality[key] = value
            self._save_settings({"quality_preset": "4", **{name: f"{val:g}" for name, val in quality.items()}},
                                ("quality_preset", *QUALITY_VALUES))
        else:
            self._save_settings({key: f"{value:g}"}, (key,))

    def save_display(self, fullscreen, mode, *, window=None, fsr=None):
        values = {"fullscreen": int(bool(fullscreen)), "screen": max(0, min(SCREEN_MODE_COUNT - 1, int(mode)))}
        if window is not None:
            values["window_resolution"] = max(0, min(len(WINDOW_RESOLUTIONS), int(window)))
        if fsr is not None:
            values["upscale_fsr"] = int(bool(fsr))
        self._save_settings(values, values)

    def normalize_external_settings(self):
        # An external INI writer may use `key = value`. The runtime expects
        # `key=value`. Preserve the native renderer's other settings and order.
        values = self.settings()
        external = {key: values[key] for key in RECOMP_SETTINGS_KEYS if key in values}
        if external:
            replace = set(external)
            if external.get("quality_preset") in dict(GRAPHICS_PROFILES + LEGACY_PROFILES):
                # RecompLauncher writes only the preset. Values left by an
                # earlier Custom choice would override it in the game.
                replace |= QUALITY_KEYS
            self._save_settings(external, replace)

    def _save_settings(self, values, replace):
        self.config.parent.mkdir(parents=True, exist_ok=True)
        try:
            lines = [line for line in self.config.read_text(encoding="utf-8").splitlines()
                     if line.partition("=")[0].strip() not in replace]
        except OSError:
            lines = []
        lines += [f"{key}={value}" for key, value in values.items()]
        fd, temporary = tempfile.mkstemp(prefix=".video-", dir=self.config.parent)
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as stream:
                stream.write("\n".join(lines) + "\n")
            os.replace(temporary, self.config)
        finally:
            Path(temporary).unlink(missing_ok=True)

    def selected(self):
        try:
            state = json.loads(self.shader_config.read_text())
            if not isinstance(state, dict):
                return None
            name = state.get("file", "")
            if isinstance(name, str) and name and Path(name).name == name and (self.library.directory / "shaders" / name).is_file():
                return self.library.directory / "shaders" / name
        except (OSError, ValueError, AttributeError):
            pass
        return None

    def clear(self):
        from model import atomic_json
        atomic_json(self.shader_config, {})

    def import_shader(self, source):
        from model import PROCESS_FLAGS, atomic_json, compiler_tool
        source = Path(source)
        if source.suffix.lower() not in (".frag", ".fs", ".glsl"):
            raise ValueError(tr("Escolha um fragment shader GLSL 330: .frag, .fs ou .glsl."))
        with source.open("rb") as stream:
            data = stream.read(262145)
        if not data or len(data) > 262144 or b"\0" in data:
            raise ValueError(tr("O shader deve ser um texto de até 256 KiB."))
        try:
            text = data.decode("utf-8-sig")
        except UnicodeDecodeError as exc:
            raise ValueError(tr("Salve o shader como texto UTF-8.")) from exc
        if not re.search(r"^\s*#version\s+330(?:\s+core)?\s*$", text, re.M):
            raise ValueError(tr("Este port usa GLSL 330. Veja o modelo de shader na aba Gráficos."))
        data = text.encode("utf-8")
        folder = self.library.directory / "shaders"
        folder.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".import-", dir=folder) as temporary:
            candidate, report = Path(temporary) / "shader.frag", Path(temporary) / "report.json"
            candidate.write_bytes(data)
            log = self.library.directory / "last-shader.log"
            try:
                with log.open("w") as output:
                    result = subprocess.run([str(compiler_tool(self.library.program, "sotc-video-tool")),
                        "--validate", str(candidate), "--report", str(report)],
                        env=self.library.game_environment(), stdout=output, stderr=subprocess.STDOUT,
                        creationflags=PROCESS_FLAGS, timeout=30)
                details = json.loads(report.read_text()) if report.is_file() else {}
            except subprocess.TimeoutExpired as exc:
                raise ValueError(tr("O driver demorou para validar o shader. Consulte last-shader.log.")) from exc
            if result.returncode or not details.get("ok"):
                raise ValueError(details.get("error") or tr("Não foi possível validar o shader. Detalhes em {path}").format(path=log))
            stem = re.sub(r"[^\w.-]", "-", source.stem, flags=re.UNICODE)[:64] or "shader"
            destination = folder / (stem + "-" + hashlib.sha256(data).hexdigest()[:12] + ".frag")
            os.replace(candidate, destination)
        atomic_json(self.shader_config, {"file": destination.name, "name": source.stem})
        return destination
