"""Launcher preferences and translations independent of the PS2 disc locale."""
from functools import lru_cache
import json
from pathlib import Path
import sys


LANGUAGES = {"pt": "Português", "en": "English", "es": "Español", "ja": "日本語"}
DEFAULT_LANGUAGE = "en"
PROMPTS = ("auto", "playstation", "xbox", "keyboard")
GRAPHICS_APIS = ("auto", "opengl", "vulkan")
PAL_RENDERERS = ("auto", "native", "gs")
SCAN_MODES = ("game", "interlaced", "progressive")
STICK_DEADZONES = {"left_stick_deadzone": "PS2X_LEFT_STICK_DEADZONE",
                   "right_stick_deadzone": "PS2X_RIGHT_STICK_DEADZONE"}
DEFAULT_STICK_DEADZONE = 18
MAX_STICK_DEADZONE = 90
active = DEFAULT_LANGUAGE
PREFERENCES = "launcher-preferences.json"


def activate(language):
    global active
    active = language if language in LANGUAGES else DEFAULT_LANGUAGE


def valid_stick_deadzone(value):
    return value is None or (type(value) is int and 0 <= value <= MAX_STICK_DEADZONE)


def preferences(directory):
    try:
        config = json.loads((directory / PREFERENCES).read_text(encoding="utf-8"))
    except (OSError, ValueError):
        config = {}
    if not isinstance(config, dict):
        config = {}
    language = config.get("language")
    prompts = config.get("button_prompts")
    campaign = config.get("campaign_languages")
    graphics_api = config.get("graphics_api")
    pal_renderer = config.get("pal_renderer")
    scan_mode = config.get("scan_mode")
    deadzones = {key: config.get(key) for key in STICK_DEADZONES}
    return {"language": language if isinstance(language, str) and language in LANGUAGES else DEFAULT_LANGUAGE,
            "campaign_languages": campaign if isinstance(campaign, dict) else {},
            "graphics_api": graphics_api if graphics_api in GRAPHICS_APIS else GRAPHICS_APIS[0],
            "pal_renderer": pal_renderer if pal_renderer in PAL_RENDERERS else PAL_RENDERERS[0],
            "scan_mode": scan_mode if scan_mode in SCAN_MODES else SCAN_MODES[0],
            "button_prompts": prompts if prompts in PROMPTS else PROMPTS[0],
            "infinite_health": config.get("infinite_health") is True,
            "infinite_grip": config.get("infinite_grip") is True,
            "launcher_fullscreen": config.get("launcher_fullscreen") is True,
            "ui_sounds": config.get("ui_sounds") is not False,
            **{key: value for key, value in deadzones.items()
               if value is not None and valid_stick_deadzone(value)}}


@lru_cache(maxsize=1)
def catalog():
    bundle = Path(getattr(sys, "_MEIPASS", Path(__file__).parent))
    path = bundle / "assets/launcher-languages.tsv"
    messages = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            source, english, spanish, japanese = line.replace(r"\n", "\n").split("\t")
            if source in messages:
                raise ValueError(f"Duplicate launcher translation: {source}")
            messages[source] = {"en": english, "es": spanish, "ja": japanese}
    return messages


def translate(text):
    return text if active == "pt" else catalog().get(text, {}).get(active, text)
