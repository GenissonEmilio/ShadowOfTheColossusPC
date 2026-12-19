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
active = DEFAULT_LANGUAGE
PREFERENCES = "launcher-preferences.json"


def activate(language):
    global active
    active = language if language in LANGUAGES else DEFAULT_LANGUAGE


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
    return {"language": language if isinstance(language, str) and language in LANGUAGES else DEFAULT_LANGUAGE,
            "campaign_languages": campaign if isinstance(campaign, dict) else {},
            "graphics_api": graphics_api if graphics_api in GRAPHICS_APIS else GRAPHICS_APIS[0],
            "pal_renderer": pal_renderer if pal_renderer in PAL_RENDERERS else PAL_RENDERERS[0],
            "scan_mode": scan_mode if scan_mode in SCAN_MODES else SCAN_MODES[0],
            "button_prompts": prompts if prompts in PROMPTS else PROMPTS[0],
            "infinite_health": config.get("infinite_health") is True,
            "infinite_grip": config.get("infinite_grip") is True,
            "launcher_fullscreen": config.get("launcher_fullscreen") is True,
            "ui_sounds": config.get("ui_sounds") is not False}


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
