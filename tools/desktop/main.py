#!/usr/bin/env python3
"""Shadow of the Colossus PC desktop launcher."""
from __future__ import annotations

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

# Compiler helpers do not need the launcher's controllers, media or updater.
if len(sys.argv) > 1 and sys.argv[1] == "--pipeline-helper":
    from pipeline import helper
    helper(sys.argv[2], sys.argv[3], sys.argv[4:])
    raise SystemExit(0)

if __name__ == "__main__" and sys.argv[1:2] in (["--prepare"], ["--play"]):
    from recomp_cli import run
    raise SystemExit(run(sys.argv[1:]))

import argparse
import ctypes
import json
import os
import re
import subprocess
import threading

from model import Library, SAVE_STATES_AVAILABLE, VERSION, assets_directory, atomic_json, data_directory, program_directory
from graphics import (FRAME_GENERATION, GAME_SETTINGS, GRAPHICS_PROFILES, LEGACY_PROFILES, MENU_LANGUAGES, VULKAN_FALLBACK,
                      WINDOW_RESOLUTIONS, GameGraphics, Graphics)
from gamepad import Gamepad
from language import (DEFAULT_STICK_DEADZONE, GRAPHICS_APIS, LANGUAGES, MAX_STICK_DEADZONE,
                      PAL_RENDERERS, PREFERENCES, PROMPTS, SCAN_MODES, STICK_DEADZONES,
                      activate, preferences, translate as tr)
from launcher_audio import LauncherAudio
from pipeline import CompilationError, PreparationProgress
from texture_mods import TextureMods
from texture_pack_import import MissingTextureDumps, report_text
from updates import (REPOSITORY, RateLimitedError, check_for_update, confirm_startup,
                     fetch_release_notes, restart_with_update, stage_update)

if sys.platform.startswith("linux"):
    if getattr(sys, "frozen", False):
        os.environ.pop("GTK_MODULES", None)
        os.environ["FONTCONFIG_FILE"] = str(assets_directory() / "fonts.conf")
    # Register the shipped fonts by absolute path. Older fontconfig resolves
    # relative font directories differently on newer Linux desktops.
    fontconfig = ctypes.CDLL("libfontconfig.so.1")
    fontconfig.FcConfigGetCurrent.restype = ctypes.c_void_p
    fontconfig.FcConfigAppFontAddFile.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    fontconfig.FcConfigAppFontAddFile.restype = ctypes.c_int
    for font_file in sorted((assets_directory() / "fonts").iterdir()):
        if font_file.suffix not in (".ttf", ".otf"):
            continue
        if not fontconfig.FcConfigAppFontAddFile(fontconfig.FcConfigGetCurrent(), os.fsencode(font_file)):
            print("Could not register bundled font", file=sys.stderr)
elif sys.platform == "win32":
    register_font = ctypes.windll.gdi32.AddFontResourceExW
    register_font.argtypes = [ctypes.c_wchar_p, ctypes.c_uint, ctypes.c_void_p]
    register_font(str(assets_directory() / "fonts/SotCLauncherJapanese-Regular.otf"), 0x10, None)

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
gi.require_foreign("cairo")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk, Pango
import cairo

from achievements_page import AchievementsPage
import controller_focus
from motion import FocusButton
from more_options import MoreOptions

WIDESCREEN_MODE = 3  # matches the persisted hostmenu::ScreenMode


def style(widget, *names):
    for name in names:
        widget.get_style_context().add_class(name)
    return widget


PAGES = (
    ("home", "Início", "⌂"), ("graphics", "Gráficos", "▥"), ("textures", "Texturas", "▧"),
    ("controls", "Controles", "⌘"), ("achievements", "Conquistas", "achievements.png"),
    ("settings", "Configurações", "settings.png"),
    ("about", "Sobre o port", "about.png"),
)
SETTINGS_PAGES = ("settings", "graphics", "textures", "controls")


def label(text, *names, wrap=False):
    widget = style(Gtk.Label(label=text), *names)
    widget.set_xalign(0)
    widget.set_line_wrap(wrap)
    return widget


def box(orientation=Gtk.Orientation.VERTICAL, spacing=0, margin=0, classes=()):
    widget = style(Gtk.Box(orientation=orientation, spacing=spacing), *classes)
    for name in ("top", "bottom", "start", "end"):
        getattr(widget, "set_margin_" + name)(margin)
    return widget


class Artwork(Gtk.DrawingArea):
    """Draw the launcher artwork at the window's aspect ratio."""

    _images = {}

    def __init__(self, small=False):
        super().__init__()
        self.small = small
        if small:
            self.set_size_request(36, 36)
        name = "icon.png" if small else "launcher-landscape.jpg"
        if name not in self._images:
            self._images[name] = GdkPixbuf.Pixbuf.new_from_file(str(assets_directory() / name))
        self.picture = self._images[name]
        self.connect("draw", self.draw)

    def draw(self, _, cr):
        w, h = self.get_allocated_width(), self.get_allocated_height()
        iw, ih = self.picture.get_width(), self.picture.get_height()
        scale = min(w / iw, h / ih) if self.small else max(w / iw, h / ih)
        cr.save()
        x = (w - iw * scale) * (.5 if self.small else .74)
        cr.translate(x, (h - ih * scale) / 2)
        cr.scale(scale, scale)
        Gdk.cairo_set_source_pixbuf(cr, self.picture, 0, 0)
        cr.paint()
        cr.restore()
        if not self.small:
            shade = cairo.LinearGradient(0, 0, w, 0)
            for at, alpha in ((0, .38), (.35, .22), (.8, 0)):
                shade.add_color_stop_rgba(at, .035, .042, .029, alpha)
            cr.set_source(shade)
            cr.paint()
            shade = cairo.LinearGradient(0, h * .62, 0, h)
            shade.add_color_stop_rgba(0, .035, .042, .029, 0)
            shade.add_color_stop_rgba(1, .035, .042, .029, .63)
            cr.set_source(shade)
            cr.paint()
        return False


class Launcher:
    def __init__(self, args, library=None):
        self.args = args
        self.library = library if library is not None else Library.for_launch(args.data_dir)
        self.preferences = preferences(self.library.directory)
        self.last_input_style = "keyboard"
        activate(self.preferences["language"])
        self.graphics = Graphics(self.library)
        self.game_option_widgets = {}
        self.texture_mods = TextureMods(self.library)
        self.texture_importing = False
        self.feedback = LauncherAudio(self.library.program, enabled=self.preferences["ui_sounds"])
        self.presentation_fullscreen = self.preferences["launcher_fullscreen"]
        self.busy = False; self.process = None; self.closing = False; self.failed = False
        self.game_graphics = GameGraphics()
        self.progress_determinate = False
        self.prepare_only = False
        self.disposed = False
        self.controller_process = None
        self.update = None
        self.checking = False
        self.updating = False
        self.restart_settings = False
        self.update_timer = None
        self.menu_open = False
        self.menu_restore_focus = None
        self.menu_page = None
        self.menu_page_origin = None
        self.menu_page_direct = False
        self.discard_settings_dialog = None
        self.syncing_settings = False
        self.more_open = False
        self.more_restore_focus = None
        provider = Gtk.CssProvider(); provider.load_from_path(str(assets_directory() / "style.css"))
        Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        settings = Gtk.Settings.get_default()
        settings.set_property("gtk-application-prefer-dark-theme", True)
        self.window = Gtk.Window(title="Shadow of the Colossus PC")
        self.window.set_wmclass("shadow-of-the-colossus-pc", "ShadowOfTheColossusPC")
        self.window.set_default_size(1280, 750); self.window.set_size_request(900, 600)
        self.window.set_position(Gtk.WindowPosition.CENTER)
        self.window.set_icon_from_file(str(assets_directory() / "icon.png"))
        self.window.connect("delete-event", self.close)
        self.window.connect("destroy", lambda *_: self.feedback.close())
        self.window.connect("key-press-event", self.presentation_key)
        self.window.connect("button-press-event", self.pointer_input)
        self.window.connect("focus-in-event", self.refresh_achievements)
        self.header = style(Gtk.HeaderBar(), "launcher-header")
        self.header.set_show_close_button(True)
        self.header.set_has_subtitle(False)
        brand = box(Gtk.Orientation.HORIZONTAL, 8)
        brand.pack_start(Artwork(small=True), False, False, 0)
        brand.pack_start(label("Shadow of the Colossus PC", "brand-title"), False, False, 0)
        self.header.pack_start(brand)
        system = "Windows" if sys.platform == "win32" else "Linux"
        self.header.pack_end(label(f"v{VERSION}  ·  {system}", "build-label"))
        self.window.set_titlebar(self.header)

        root = self.content_root = box(classes=("launcher-root",))
        self.shell = Gtk.Overlay()
        self.shell.add(Artwork())
        self.shell.add_overlay(root)
        self.window.add(self.shell)

        stage = box(spacing=4, classes=("scene-content",))
        self.masthead = Gtk.Revealer()
        self.masthead.set_transition_type(Gtk.RevealerTransitionType.SLIDE_DOWN)
        self.masthead.set_transition_duration(200)
        title = box(classes=("launcher-masthead",))
        title.pack_start(label("SHADOW OF THE", "masthead-prefix"), False, False, 0)
        title.pack_start(label("Colossus", "masthead-title"), False, False, 0)
        self.masthead.add(title)
        stage.pack_start(self.masthead, False, False, 0)

        scene = box(Gtk.Orientation.HORIZONTAL, 20)
        stage.pack_start(scene, True, True, 0)
        scene.pack_start(self.build_rail(), False, False, 0)
        body = box(classes=("main-content",))
        self.page_scroller = style(Gtk.ScrolledWindow(), "main-scroll")
        self.page_scroller.set_shadow_type(Gtk.ShadowType.NONE)
        self.page_scroller.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        self.page_scroller.set_propagate_natural_width(True)
        self.page_scroller.set_max_content_width(680)
        self.page_scroller.set_halign(Gtk.Align.START)
        self.page_scroller.add(body)
        scene.pack_start(self.page_scroller, True, True, 0)
        self.stack = Gtk.Stack()
        self.stack.set_transition_duration(220)
        self.stack.set_hhomogeneous(False)
        self.stack.set_vhomogeneous(False)
        body.pack_start(self.stack, True, True, 0)
        self.achievements = AchievementsPage(self.library, self.preferences["language"])
        pages = {
            "home": Gtk.Box(), "graphics": self.graphics_page(), "textures": self.textures_page(),
            "controls": self.controls(), "achievements": self.achievements,
            "settings": self.settings_page(), "about": style(self.about(), "about-page"),
        }
        for name, page in pages.items():
            holder = box()
            holder.pack_start(page, True, True, 0)
            self.stack.add_named(holder, name)
        root.pack_start(stage, True, True, 0)
        root.pack_end(self.build_footer(), False, False, 0)
        root.pack_end(self.build_status_strip(), False, False, 0)
        self.build_menu()
        self.build_more_popup()
        self.connect_feedback(self.shell)
        self.window.connect("set-focus", self.focus_feedback)
        self.window.show_all()
        self.navigate("home")
        self.stack.set_transition_type(Gtk.StackTransitionType.CROSSFADE)
        self.set_presentation(self.presentation_fullscreen)
        self.progress.hide()
        if self.library.disc:
            self.set_ready()
        else:
            self.play_button.set_sensitive(False)
            self.status.set_text(tr("Escolha sua ROM para começar."))
        self.refresh_prepare_controls()
        self.focus_gamepad_page()
        if args.page == "more":
            self.set_more_options_open(True)
        elif args.page != "home":
            self.open_rail_page(self.nav.get(args.page), args.page)
        target = Gtk.TargetEntry.new("text/uri-list",0,0)
        self.drop.drag_dest_set(Gtk.DestDefaults.ALL,[target],Gdk.DragAction.COPY)
        self.drop.connect("drag-data-received", self.dropped)
        self.gamepad = Gamepad(self.library.program, self.library.directory / "controllers/gamecontrollerdb.txt")
        self.gamepad_timer = GLib.timeout_add(33, self.poll_gamepad)
        if args.rom:
            GLib.timeout_add(300,lambda: self.prepare(args.rom) or False)
        elif args.test_game:
            GLib.timeout_add(300,self.play)
        elif args.screenshot:
            GLib.timeout_add(700,self.capture_and_exit)
        if (not (args.test_game or args.screenshot or getattr(args, "no_update_check", False))
                and (self.library.program / "release.json").is_file()):
            GLib.idle_add(self.check_updates)
            self.update_timer = GLib.timeout_add_seconds(30 * 60, self.periodic_check)
        error_file = self.library.directory / "launcher-update-error.txt"
        if error_file.is_file():
            detail = error_file.read_text(encoding="utf-8-sig", errors="replace")
            error_file.unlink()
            GLib.idle_add(self.error, tr("A atualização falhou"), detail)
        if self.library.portable_error:
            GLib.idle_add(self.error, tr("Não foi possível abrir o perfil portátil"),
                          tr("O launcher está usando o perfil anterior. Você pode tentar novamente em Configurações.")
                          + "\n\n" + str(self.library.portable_error))

    def connect_feedback(self, widget):
        if isinstance(widget, Gtk.Button):
            widget.connect("button-press-event", self.pointer_feedback)
            widget.connect("enter-notify-event", self.hover_feedback)
        if isinstance(widget, Gtk.Container):
            for child in widget.get_children():
                self.connect_feedback(child)

    def focus_feedback(self, window, widget):
        if widget is not None and window.is_active():
            self.feedback.play("focus")

    def pointer_feedback(self, widget, event):
        self.last_input_style = "keyboard"
        if event.button == 1 and widget.is_sensitive():
            self.feedback.play("confirm")
        return False

    def pointer_input(self, _widget, _event):
        self.last_input_style = "keyboard"
        return False

    def hover_feedback(self, widget, event):
        if event.detail != Gdk.NotifyType.INFERIOR and widget.is_sensitive():
            self.feedback.play("focus")
        return False

    def presentation_key(self, _window, event):
        self.last_input_style = "keyboard"
        if self.more_open and event.keyval in (Gdk.KEY_Escape, Gdk.KEY_F1):
            if event.keyval != Gdk.KEY_Escape or not self.more_options.close_saves():
                self.set_more_options_open(False)
            return True
        focus = controller_focus.focus_widget(self.window)
        combo_open = isinstance(focus, Gtk.ComboBox) and focus.get_property("popup-shown")
        if self.menu_page is not None and not combo_open:
            if event.keyval == Gdk.KEY_Escape:
                self.close_menu_page()
                return True
            if event.keyval in (Gdk.KEY_Tab, Gdk.KEY_ISO_Left_Tab):
                controls = list(controller_focus.focusables(self.menu_popup))
                if controls:
                    backwards = (event.keyval == Gdk.KEY_ISO_Left_Tab
                                 or event.state & Gdk.ModifierType.SHIFT_MASK)
                    if focus in controls:
                        index = (controls.index(focus) + (-1 if backwards else 1)) % len(controls)
                    else:
                        index = -1 if backwards else 0
                    controller_focus.grab(controls[index])
                return True
        if event.keyval == Gdk.KEY_F11:
            self.toggle_presentation()
            return True
        if event.keyval == Gdk.KEY_F1:
            self.toggle_menu()
            return True
        if not self.gamepad_available():
            return False
        if isinstance(focus, (Gtk.Entry, Gtk.TextView)):
            return False
        # Let an open native dropdown consume its own navigation keys.
        if combo_open:
            return False
        action = {Gdk.KEY_Up: "up", Gdk.KEY_Down: "down",
                  Gdk.KEY_Left: "left", Gdk.KEY_Right: "right",
                  Gdk.KEY_Return: "confirm", Gdk.KEY_KP_Enter: "confirm",
                  Gdk.KEY_Escape: "back", Gdk.KEY_Page_Up: "previous",
                  Gdk.KEY_Page_Down: "next"}.get(event.keyval)
        if action:
            self.gamepad_action(self.window, action)
            return True
        return False

    def build_menu(self):
        self.menu_overlay = Gtk.Revealer()
        self.menu_overlay.set_transition_type(Gtk.RevealerTransitionType.CROSSFADE)
        self.menu_overlay.set_transition_duration(180)
        self.menu_overlay.set_halign(Gtk.Align.FILL)
        self.menu_overlay.set_valign(Gtk.Align.FILL)
        dim = style(Gtk.EventBox(), "menu-shade")
        dim.connect("button-press-event", self.dismiss_menu)
        self.menu_overlay.add(dim)
        self.menu_revealer = Gtk.Revealer()
        self.menu_revealer.set_transition_type(Gtk.RevealerTransitionType.SLIDE_RIGHT)
        self.menu_revealer.set_transition_duration(220)
        self.menu_revealer.set_halign(Gtk.Align.START)
        self.menu_revealer.set_valign(Gtk.Align.FILL)
        self.menu_panel = box(spacing=9, classes=("side-menu",))
        self.menu_panel.set_size_request(290, -1)
        self.menu_panel.pack_start(label("Shadow of the Colossus", "panel-title"), False, False, 16)
        self.menu_buttons = {}
        for name, title, _icon in PAGES:
            button = style(FocusButton(label=tr(title)), "menu-item")
            button.get_child().set_xalign(0)
            button.connect("clicked", lambda _, page=name: self.menu_navigate(page))
            self.menu_panel.pack_start(button, False, False, 0)
            self.menu_buttons[name] = button
        saves = style(FocusButton(label=tr("Meus saves")), "menu-item")
        saves.get_child().set_xalign(0)
        saves.connect("clicked", lambda *_: self.menu_navigate("saves"))
        self.menu_panel.pack_start(saves, False, False, 0)
        self.menu_buttons["saves"] = saves
        self.menu_panel.pack_start(Gtk.Box(), True, True, 0)
        close = style(FocusButton(label=tr("Fechar menu")), "secondary")
        close.connect("clicked", self.toggle_menu)
        self.menu_panel.pack_start(close, False, False, 0)
        panel_surface = Gtk.EventBox()
        panel_surface.add(self.menu_panel)
        self.menu_revealer.add(panel_surface)
        for revealer in (self.menu_overlay, self.menu_revealer):
            revealer.set_no_show_all(True)
            revealer.get_child().show_all()
            revealer.connect("notify::child-revealed", self.hide_closed_menu_layer)
            self.shell.add_overlay(revealer)

        self.menu_popup = Gtk.Overlay()
        self.menu_popup.set_no_show_all(True)
        shade = style(Gtk.EventBox(), "menu-shade")
        shade.connect("button-press-event", self.dismiss_menu)
        self.menu_popup.add(shade)
        panel = style(Gtk.EventBox(), "more-options-popup")
        panel.set_halign(Gtk.Align.CENTER)
        panel.set_valign(Gtk.Align.CENTER)
        content = box(spacing=12)
        heading = box(Gtk.Orientation.HORIZONTAL, spacing=16, classes=("more-options-heading",))
        self.menu_page_title = label("", "section-title")
        self.menu_page_back = style(FocusButton(label=tr("Voltar")), "secondary")
        self.menu_page_back.connect("clicked", lambda *_: self.close_menu_page())
        heading.pack_start(self.menu_page_back, False, False, 0)
        self.menu_tabs = box(Gtk.Orientation.HORIZONTAL, spacing=6)
        self.menu_tab_buttons = {}
        for page in SETTINGS_PAGES:
            button = style(FocusButton(label=self.menu_buttons[page].get_label()), "secondary")
            button.connect("clicked", lambda _, name=page: self.menu_navigate(name))
            self.menu_tabs.pack_start(button, True, True, 0)
            self.menu_tab_buttons[page] = button
        heading.pack_start(self.menu_tabs, True, True, 16)
        heading.pack_start(self.menu_page_title, True, True, 0)
        content.pack_start(heading, False, False, 0)
        self.settings_header.show_all()
        self.settings_header.set_no_show_all(True)
        self.settings_header.hide()
        content.pack_start(self.settings_header, False, False, 0)
        self.menu_page_scroll = Gtk.ScrolledWindow()
        self.menu_page_scroll.set_policy(Gtk.PolicyType.AUTOMATIC, Gtk.PolicyType.AUTOMATIC)
        self.menu_page_scroll.set_min_content_width(620)
        self.menu_page_scroll.set_max_content_width(720)
        self.menu_page_scroll.set_max_content_height(465)
        self.menu_page_scroll.set_propagate_natural_width(True)
        self.menu_page_scroll.set_propagate_natural_height(True)
        self.menu_page_scroll.set_overlay_scrolling(False)
        self.menu_page_body = box(margin=18)
        self.menu_page_scroll.add(self.menu_page_body)
        content.pack_start(self.menu_page_scroll, True, True, 0)
        panel.add(content)
        self.menu_popup.add_overlay(panel)
        shade.show()
        panel.show_all()
        self.shell.add_overlay(self.menu_popup)

    def hide_closed_menu_layer(self, revealer, *_):
        # A collapsed revealer can retain an input window even when its
        # GtkOverlay child is marked pass-through. Unmap it after the fade.
        if not self.menu_open and not revealer.get_child_revealed():
            revealer.hide()

    def toggle_menu(self, *_):
        self.set_menu_open(not self.menu_open)

    def set_menu_open(self, opened):
        if opened == self.menu_open:
            return True
        if opened:
            self.menu_restore_focus = self.window.get_focus()
        else:
            if not self.can_leave_settings():
                return False
            if self.menu_page is not None:
                self.hide_menu_page(restore_focus=False)
        self.menu_open = opened
        self.content_root.set_sensitive(not opened)
        for revealer in (self.menu_overlay, self.menu_revealer):
            if opened:
                revealer.show()
            revealer.set_reveal_child(opened)
        if opened:
            self.window.set_focus_visible(True)
            controller_focus.grab(self.menu_buttons[self.stack.get_visible_child_name()])
        elif self.menu_restore_focus is not None and self.menu_restore_focus.get_mapped():
            controller_focus.grab(self.menu_restore_focus)
        self.feedback.play("confirm" if opened else "back")
        return True

    def dismiss_menu(self, _widget, event):
        if event.button == 1:
            self.set_menu_open(False)
        return True

    def menu_navigate(self, page):
        if page == "home":
            if self.set_menu_open(False):
                self.navigate(page)
                self.focus_gamepad_page()
            return
        switching = self.menu_page is not None
        if switching:
            if page == self.menu_page[0]:
                controller_focus.grab(self.menu_tab_buttons[page])
                return
            if not self.can_leave_settings():
                return
            self.restore_menu_page()
        else:
            self.menu_page_origin = self.menu_buttons[page]
        if page == "graphics":
            self.refresh_graphics()
        if page == "settings":
            self.reset_settings_form()
        if page == "achievements":
            self.achievements.refresh()
        holder = self.stack.get_child_by_name(page)
        if holder is not None:
            widget, = holder.get_children()
            holder.remove(widget)
        else:
            widget = self.build_saves_panel(self.window, margin=0)
            self.connect_feedback(widget)
            widget.show_all()
        self.menu_page = page, widget, holder
        self.settings_header.set_visible(page == "settings")
        self.menu_tabs.set_visible(page in SETTINGS_PAGES)
        for name, button in self.menu_tab_buttons.items():
            context = button.get_style_context()
            (context.add_class if name == page else context.remove_class)("active")
        self.menu_page_title.set_visible(page == "saves")
        self.menu_page_title.set_text(self.menu_buttons[page].get_label())
        # Reset the inherited insensitive state from the dimmed main content
        # when moving the existing controls into this interactive popup.
        self.menu_page_body.set_sensitive(False)
        self.menu_page_body.pack_start(widget, True, True, 0)
        self.menu_page_body.set_sensitive(True)
        self.menu_revealer.set_sensitive(False)
        self.menu_popup.show()
        adjustment = self.menu_page_scroll.get_vadjustment()
        adjustment.set_value(adjustment.get_lower())
        self.window.set_focus_visible(True)
        controller_focus.grab(self.menu_tab_buttons[page] if switching else self.menu_page_back)
        self.feedback.play("confirm")

    def open_rail_page(self, button, page):
        if self.menu_page is not None:
            self.menu_navigate(page)
            return
        if page == "home":
            self.navigate(page)
            return
        self.menu_restore_focus = button if button is not None and button.get_mapped() else self.menu_button
        self.menu_open = True
        self.menu_page_direct = True
        self.content_root.set_sensitive(False)
        self.menu_navigate(page)

    def restore_menu_page(self):
        _, widget, holder = self.menu_page
        self.menu_page = None
        self.settings_header.hide()
        self.menu_page_body.remove(widget)
        if holder is not None:
            holder.pack_start(widget, True, True, 0)
        else:
            widget.destroy()

    def close_menu_page(self):
        if self.menu_page is None:
            return False
        if self.menu_page_direct:
            self.set_menu_open(False)
        elif self.can_leave_settings():
            self.hide_menu_page(restore_focus=True)
        return True

    def hide_menu_page(self, *, restore_focus):
        self.menu_page_direct = False
        self.menu_popup.hide()
        self.restore_menu_page()
        self.menu_revealer.set_sensitive(True)
        if restore_focus:
            controller_focus.grab(self.menu_page_origin)
            self.feedback.play("back")
        self.menu_page_origin = None

    def toggle_presentation(self, *_):
        enabled = not self.presentation_fullscreen
        values = {**preferences(self.library.directory), "launcher_fullscreen": enabled}
        try:
            atomic_json(self.library.directory / PREFERENCES, values)
        except OSError as exc:
            self.error(tr("Não foi possível salvar as configurações"), str(exc))
            return
        self.preferences = values
        self.set_presentation(enabled)

    def set_presentation(self, enabled):
        self.presentation_fullscreen = enabled
        self.presentation_button.set_label(tr("Sair da tela cheia") if enabled else tr("Tela cheia"))
        self.header.set_visible(not enabled)
        context = self.window.get_style_context()
        if enabled:
            context.add_class("picture-mode")
            self.window.fullscreen()
        else:
            context.remove_class("picture-mode")
            self.window.unfullscreen()

    def gamepad_window(self):
        # Only a focused launcher window or one of its own dialogs can receive input.
        for window in Gtk.Window.list_toplevels():
            if not window.is_active() or not window.get_visible():
                continue
            parent = window
            while parent and parent != self.window:
                parent = parent.get_transient_for()
            if parent == self.window:
                return window
        return None

    def gamepad_available(self):
        return not (self.busy or self.process or self.controller_process)

    def resolved_prompt_style(self):
        mode = self.preferences["button_prompts"]
        return self.last_input_style if mode == "auto" else mode

    def controller_hint_text(self):
        resolved = self.resolved_prompt_style()
        if resolved == "keyboard":
            return tr("Setas mover · Enter confirmar · Esc voltar · F1 menu · F11 tela cheia")
        xbox = resolved == "xbox"
        confirm, back, tabs, start = ("A", "B", "LB/RB", "Menu") if xbox else ("✕", "○", "L1/R1", "Options")
        return tr("Direcional/analógico mover · {confirm} confirmar · {back} voltar · {tabs} trocar aba · {start} jogar · Select menu").format(
            confirm=confirm, back=back, tabs=tabs, start=start)

    def poll_gamepad(self):
        target = self.gamepad_window() if self.gamepad_available() else None
        if target != getattr(self, "gamepad_target", None):
            self.gamepad.reset_navigation()
            self.gamepad_target = target
        actions = self.gamepad.poll(target is not None)
        if self.gamepad.activity_serial != getattr(self, "gamepad_activity_serial", 0):
            self.gamepad_activity_serial = self.gamepad.activity_serial
            self.last_input_style = self.gamepad.last_style
        hint = self.controller_hint_text() if self.gamepad.connected else tr("Setas mover · Enter confirmar · Esc voltar · F1 menu · F11 tela cheia")
        if self.gamepad_hint.get_text() != hint:
            self.gamepad_hint.set_text(hint)
        if self.gamepad.connected:
            diagnostic = tr("Controle no launcher: {devices}").format(devices=", ".join(self.gamepad.device_names))
        elif self.gamepad.unmapped_devices:
            diagnostic = tr("Controle sem mapeamento: {devices}. Use Configurar meu controle.").format(
                devices=", ".join(self.gamepad.unmapped_devices))
        elif self.gamepad.error:
            diagnostic = tr("Não foi possível iniciar a leitura do controle. Teclado e mouse continuam disponíveis.")
        else:
            diagnostic = tr("Nenhum controle detectado. Conecte um controle; a detecção é automática.")
        if self.controller_detection.get_text() != diagnostic:
            self.controller_detection.set_text(diagnostic)
            self.controller_detection.set_tooltip_text(self.gamepad.error)
        if actions:
            # Dispatch outside the timer so Gtk.Dialog.run() can keep polling
            # in its nested loop while the triggering action is still running.
            GLib.idle_add(self.dispatch_gamepad_action, target, actions[0])
        return True

    def dispatch_gamepad_action(self, target, action):
        if self.gamepad_available() and self.gamepad_window() == target:
            self.gamepad_action(target, action)
        return False

    def gamepad_action(self, target, action):
        if target is None:
            return
        target.set_focus_visible(True)
        is_main = target == self.window
        focus = controller_focus.focus_widget(target)
        if is_main and self.more_open:
            if action in ("back", "menu"):
                if action != "back" or not self.more_options.close_saves():
                    self.set_more_options_open(False)
            elif focus is not None and focus.is_ancestor(self.more_options.page):
                if action == "confirm":
                    self.confirm_gamepad_focus(target, focus)
                elif action in ("up", "down", "left", "right"):
                    controller_focus.move(target, focus, action, scope=self.more_options.page)
            return
        if is_main and action == "menu":
            self.toggle_menu()
            return
        if is_main and self.menu_open:
            if action == "back":
                if not self.close_menu_page():
                    self.set_menu_open(False)
            elif action in ("previous", "next"):
                if self.menu_page is not None and self.menu_page[0] in SETTINGS_PAGES:
                    index = SETTINGS_PAGES.index(self.menu_page[0])
                    step = 1 if action == "next" else -1
                    self.menu_navigate(SETTINGS_PAGES[(index + step) % len(SETTINGS_PAGES)])
            else:
                scope = self.menu_popup if self.menu_page is not None else self.menu_panel
                if focus is not None and focus.is_ancestor(scope):
                    if action == "confirm":
                        self.confirm_gamepad_focus(target, focus)
                    elif action in ("up", "down", "left", "right"):
                        self.move_gamepad_focus(target, focus, action, scope=scope)
            return
        if is_main and action in ("previous", "next"):
            self.open_rail_page(focus, "graphics" if action == "next" else "controls")
        elif action == "back":
            if is_main:
                page = self.stack.get_visible_child_name()
                if page != "home":
                    self.feedback.play("back")
                    self.navigate("home")
                    self.focus_gamepad_page()
                elif self.presentation_fullscreen:
                    self.feedback.play("back")
                    self.toggle_presentation()
            elif isinstance(target, Gtk.Dialog):
                self.feedback.play("back")
                target.response(Gtk.ResponseType.CANCEL)
        elif action == "play":
            if is_main and self.play_button.is_sensitive():
                self.feedback.play("confirm")
                self.play_button.clicked()
            elif not is_main:
                default = target.get_default_widget()
                if default is not None and default.is_sensitive():
                    self.confirm_gamepad_focus(target, default)
        elif action == "parent":
            if isinstance(target, Gtk.FileChooserDialog):
                chooser = next((widget for widget in controller_focus.widgets(target)
                                if isinstance(widget, Gtk.FileChooserWidget)), None)
                if chooser is not None:
                    chooser.emit("up-folder")
                    self.feedback.play("back")
        elif focus is None or not focus.is_sensitive() or not focus.get_mapped():
            if is_main:
                self.focus_gamepad_page()
            else:
                first = next(controller_focus.focusables(target), None)
                if first is not None:
                    controller_focus.grab(first)
        elif action == "confirm":
            self.confirm_gamepad_focus(target, focus)
        elif action in ("previous", "next"):
            direction = Gtk.DirectionType.TAB_BACKWARD if action == "previous" else Gtk.DirectionType.TAB_FORWARD
            target.child_focus(direction)
        elif action in ("up", "down", "left", "right"):
            self.move_gamepad_focus(target, focus, action)

    def confirm_gamepad_focus(self, target, focus):
        if isinstance(focus, Gtk.ComboBox):
            self.feedback.play("confirm")
            self.choose_combo_option(target, focus)
        elif isinstance(focus, Gtk.Button):
            self.feedback.play("confirm")
            focus.clicked()
        elif isinstance(focus, Gtk.TreeView):
            path, column = focus.get_cursor()
            column = column or focus.get_column(0)
            if path is not None and column is not None:
                self.feedback.play("confirm")
                focus.row_activated(path, column)
        elif isinstance(focus, Gtk.IconView):
            _, path, _ = focus.get_cursor()
            if path is not None:
                self.feedback.play("confirm")
                focus.item_activated(path)
        elif isinstance(focus, Gtk.ListBoxRow):
            self.feedback.play("confirm")
            focus.activate()
        elif focus.activate():
            self.feedback.play("confirm")

    def move_gamepad_focus(self, target, focus, action, *, scope=None):
        if isinstance(focus, Gtk.ComboBox) and action in ("left", "right"):
            current = focus.get_active()
            index = current + (1 if action == "right" else -1)
            if 0 <= index < len(focus.get_model()):
                focus.set_active(index)
                self.feedback.play("focus")
        elif isinstance(focus, (Gtk.Range, Gtk.SpinButton)) and action in ("left", "right"):
            previous = focus.get_value()
            step = focus.get_adjustment().get_step_increment() * (1 if action == "right" else -1)
            focus.set_value(previous + step)
            if focus.get_value() != previous:
                self.feedback.play("focus")
        elif isinstance(focus, (Gtk.TreeView, Gtk.IconView)) and action in ("up", "down"):
            index = int(isinstance(focus, Gtk.IconView))
            previous = focus.get_cursor()[index]
            key = Gdk.KEY_Up if action == "up" else Gdk.KEY_Down
            Gtk.bindings_activate(focus, key, Gdk.ModifierType(0))
            if str(focus.get_cursor()[index]) != str(previous):
                self.feedback.play("focus")
        else:
            self.move_gamepad_widget(target, focus, action, scope=scope)

    def move_gamepad_widget(self, target, focus, action, *, scope=None):
        viewport = focus.get_ancestor(Gtk.Viewport)
        vertical = action in ("up", "down")
        if vertical and viewport is not None:
            # Traverse the scrollable content before considering the persistent
            # rows above and below it, even when the next widget is off-screen.
            if controller_focus.move(target, focus, action, scope=viewport):
                return
            adjustment = viewport.get_vadjustment()
            previous = adjustment.get_value()
            delta = max(42, adjustment.get_step_increment())
            adjustment.set_value(previous + (delta if action == "down" else -delta))
            if adjustment.get_value() != previous:
                return
        controller_focus.move(target, focus, action, scope=scope)

    def choose_combo_option(self, target, combo):
        model = combo.get_model()
        if not model or not len(model):
            return
        dialog = style(Gtk.Dialog(title=tr("Escolha uma opção"), transient_for=target, modal=True), "controller-dialog")
        dialog.add_button(tr("Cancelar"), Gtk.ResponseType.CANCEL)
        dialog.set_default_size(460, min(480, 94 + len(model) * 46))
        scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER, vscrollbar_policy=Gtk.PolicyType.AUTOMATIC)
        options = box(spacing=6, margin=16)
        buttons = []
        for index, row in enumerate(model):
            button = style(Gtk.Button(label=row[combo.get_entry_text_column()]), "secondary")
            if index == combo.get_active():
                button.get_style_context().add_class("active")
            button.connect("clicked", lambda _, response=index: dialog.response(response))
            options.pack_start(button, False, False, 0)
            buttons.append(button)
        scroll.add(options)
        dialog.get_content_area().pack_start(scroll, True, True, 0)
        self.connect_dialog_feedback(dialog)
        dialog.show_all()
        current = buttons[max(0, combo.get_active())]
        current.grab_focus()
        GLib.idle_add(controller_focus.reveal, current)
        response = dialog.run()
        dialog.destroy()
        if response >= 0:
            combo.set_active(response)
        controller_focus.grab(combo)

    def focus_gamepad_page(self):
        page = self.stack.get_visible_child_name()
        if page == "home":
            preferred = self.play_button if self.play_button.is_sensitive() else self.choose_button
            if preferred.is_sensitive():
                controller_focus.grab(preferred)
                return
        preferred = next(controller_focus.focusables(self.stack.get_visible_child()), self.nav[page])
        controller_focus.grab(preferred)

    def configure_file_chooser(self, dialog):
        self.connect_dialog_feedback(dialog)
        resolved = self.resolved_prompt_style()
        if resolved == "keyboard":
            hint = label(tr("Setas mover · Enter confirmar · Esc voltar"), "small", wrap=True)
            dialog.set_extra_widget(hint)
            hint.show()
            return
        xbox = resolved == "xbox"
        back, parent, tabs, start = ("B", "Y", "LB/RB", "Menu") if xbox else ("○", "△", "L1/R1", "Options")
        hint = label(tr("{tabs} alternar regiões · {parent} pasta acima · {back} voltar · {start} aceitar").format(
            parent=parent, back=back, tabs=tabs, start=start), "small", wrap=True)
        dialog.set_extra_widget(hint)
        hint.show()

    def connect_dialog_feedback(self, dialog):
        self.connect_feedback(dialog)
        dialog.connect("set-focus", self.focus_feedback)

    def build_rail(self):
        rail = self.navigation_rail = box(spacing=4, classes=("navigation-rail",))
        self.play_button = self.icon_button("Iniciar jogo", "▶", self.play, "nav", "primary-action")
        self.play_caption = self.play_button.get_child().get_children()[-1]
        rail.pack_start(self.play_button, False, False, 0)
        self.nav = {}
        for key, title, icon in PAGES:
            button = self.rail_action(title, icon, lambda item, name=key: self.open_rail_page(item, name))
            rail.pack_start(button, False, False, 0)
            self.nav[key] = button
        self.more_button = self.rail_action("Mais opções", "›", lambda *_: self.set_more_options_open(True))
        rail.pack_start(self.more_button, False, False, 0)
        rail.pack_start(self.repository_button("nav"), False, False, 0)
        self.exit_button = self.rail_action("Sair", "exit.png", self.close)
        rail.pack_start(self.exit_button, False, False, 0)
        self.compile_button = style(FocusButton(label=tr("Compilar / atualizar")), "secondary")
        self.compile_button.set_tooltip_text(tr("Prepara a compilação em segundo plano. Inicie o jogo quando quiser."))
        self.compile_button.connect("clicked", self.compile_game)

        scroll = style(Gtk.ScrolledWindow(), "rail-scroll")
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_overlay_scrolling(False)
        scroll.set_propagate_natural_width(True)
        scroll.set_shadow_type(Gtk.ShadowType.NONE)
        scroll.add(rail)
        return scroll

    def rail_action(self, title, icon, callback):
        return self.icon_button(title, icon, callback, "nav")

    def icon_button(self, title, icon, callback, *appearance):
        button = style(FocusButton(), *appearance)
        row = box(Gtk.Orientation.HORIZONTAL, 12)
        if icon.endswith(".png"):
            pixbuf = GdkPixbuf.Pixbuf.new_from_file_at_scale(
                str(assets_directory() / "menu" / icon), 32, 32, True)
            symbol = Gtk.Image.new_from_pixbuf(pixbuf)
        else:
            symbol = label(icon, "rail-icon")
            symbol.set_width_chars(2)
            symbol.set_size_request(32, -1)
            symbol.set_xalign(.5)
        row.pack_start(symbol, False, False, 0)
        row.pack_start(label(tr(title), "rail-label"), True, True, 0)
        button.add(row)
        button.get_accessible().set_name(tr(title))
        button.connect("clicked", callback)
        return button

    def repository_button(self, appearance):
        button = style(FocusButton(), appearance)
        row = box(Gtk.Orientation.HORIZONTAL, 12)
        pixbuf = GdkPixbuf.Pixbuf.new_from_file_at_scale(
            str(assets_directory() / "github-colossus.png"), 28, 28, True)
        icon = Gtk.Image.new_from_pixbuf(pixbuf)
        icon.set_size_request(32, -1)
        row.pack_start(icon, False, False, 0)
        row.pack_start(label("GitHub", "rail-label"), True, True, 0)
        button.add(row)
        button.get_accessible().set_name(tr("Repositório no GitHub"))
        button.set_tooltip_text(tr("Abrir o repositório do projeto no GitHub"))
        button.connect("clicked", lambda *_: self.open_browser(f"https://github.com/{REPOSITORY}"))
        return button

    def open_browser(self, url):
        from desktop_services import open_url

        def worker():
            try:
                open_url(url)
            except OSError as exc:
                GLib.idle_add(self.error, tr("Não foi possível abrir o aplicativo padrão"), str(exc))

        threading.Thread(target=worker, daemon=True).start()

    def build_status_strip(self):
        strip = self.status_strip = box(Gtk.Orientation.HORIZONTAL, 12, classes=("status-strip",))
        self.drop = style(Gtk.EventBox(), "drop-zone")
        self.drop.set_tooltip_text(tr("Dica: você também pode arrastar o arquivo para a área acima."))
        disc = box(Gtk.Orientation.HORIZONTAL, 10, classes=("disc-status",))
        disc.pack_start(Artwork(small=True), False, False, 0)
        info = box(spacing=2)
        self.file_title = label(tr("Selecione sua ROM"), "file-title")
        self.file_title.set_ellipsize(Pango.EllipsizeMode.MIDDLE)
        self.file_title.set_max_width_chars(23)
        info.pack_start(self.file_title, False, False, 0)
        self.file_subtitle = label(tr("ISO, RAR, ZIP ou 7Z · edições USA e PAL"), "small")
        self.file_subtitle.set_ellipsize(Pango.EllipsizeMode.END)
        self.file_subtitle.set_max_width_chars(28)
        info.pack_start(self.file_subtitle, False, False, 0)
        self.status = label(tr("Escolha sua ROM para começar."), "status")
        self.status.set_ellipsize(Pango.EllipsizeMode.END)
        self.status.set_max_width_chars(30)
        info.pack_start(self.status, False, False, 0)
        self.prepare_detail = label("", "small", wrap=True)
        self.prepare_detail.set_max_width_chars(30)
        self.prepare_detail.set_no_show_all(True)
        info.pack_start(self.prepare_detail, False, False, 0)
        self.progress = Gtk.ProgressBar()
        self.progress.set_no_show_all(True)
        info.pack_start(self.progress, False, False, 0)
        disc.pack_start(info, True, True, 0)
        self.choose_button = style(FocusButton(label=tr("Escolher arquivo…")), "secondary", "strip-action")
        self.choose_button.set_valign(Gtk.Align.CENTER)
        self.choose_button.connect("clicked", self.choose)
        disc.pack_start(self.choose_button, False, False, 0)
        self.drop.add(disc)
        strip.pack_start(self.drop, True, True, 0)
        strip.pack_start(Gtk.Separator(orientation=Gtk.Orientation.VERTICAL), False, False, 0)
        strip.pack_start(self.updates_panel(), True, True, 0)
        return strip

    def build_footer(self):
        footer = box(Gtk.Orientation.HORIZONTAL, 9, classes=("footer",))
        self.menu_button = style(FocusButton(label=tr("Menu")), "footer-action")
        self.menu_button.set_tooltip_text(tr("Abrir menu · F1"))
        self.menu_button.connect("clicked", self.toggle_menu)
        footer.pack_start(self.menu_button, False, False, 0)
        self.gamepad_hint = label(self.controller_hint_text(), "input-hint", wrap=True)
        footer.pack_start(self.gamepad_hint, True, True, 0)
        self.presentation_button = style(FocusButton(), "footer-action")
        self.presentation_button.set_tooltip_text("F11")
        self.presentation_button.connect("clicked", self.toggle_presentation)
        footer.pack_start(self.presentation_button, False, False, 0)
        self.update_save_hint()
        return footer

    def build_more_popup(self):
        self.more_options = MoreOptions(self, box=box, label=label, style=style)
        self.more_popup = Gtk.Revealer()
        self.more_popup.set_no_show_all(True)
        self.more_popup.set_transition_type(Gtk.RevealerTransitionType.CROSSFADE)
        self.more_popup.set_transition_duration(180)
        self.more_popup.set_halign(Gtk.Align.FILL)
        self.more_popup.set_valign(Gtk.Align.FILL)

        layer = Gtk.Overlay()
        shade = self.more_shade = style(Gtk.EventBox(), "menu-shade")
        shade.connect("button-press-event", self.dismiss_more_options)
        layer.add(shade)
        scroll = self.more_scroller = style(Gtk.ScrolledWindow(), "more-options-popup")
        scroll.set_halign(Gtk.Align.CENTER)
        scroll.set_valign(Gtk.Align.CENTER)
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_propagate_natural_width(True)
        scroll.set_propagate_natural_height(True)
        scroll.set_max_content_width(720)
        scroll.set_max_content_height(530)
        scroll.add(self.more_options.page)
        layer.add_overlay(scroll)
        self.more_popup.add(layer)
        layer.show_all()
        self.more_popup.connect("notify::child-revealed", self.hide_closed_more_options)
        self.shell.add_overlay(self.more_popup)

    def dismiss_more_options(self, _, event):
        if event.button == 1:
            self.set_more_options_open(False)
        return True

    def hide_closed_more_options(self, popup, *_):
        if not self.more_open and not popup.get_child_revealed():
            popup.hide()
            self.more_options.close_saves(restore_focus=False)

    def set_more_options_open(self, opened):
        if opened == self.more_open:
            return
        if opened:
            if not self.set_menu_open(False):
                return
            self.more_restore_focus = self.window.get_focus() or self.more_button
        self.more_open = opened
        self.content_root.set_sensitive(not opened)
        if opened:
            self.more_options.close_saves(restore_focus=False)
            self.more_options.refresh()
            self.more_popup.set_sensitive(True)
            self.more_popup.show()
            adjustment = self.more_scroller.get_vadjustment()
            adjustment.set_value(adjustment.get_lower())
            self.more_popup.set_reveal_child(True)
            self.window.set_focus_visible(True)
            first = next(controller_focus.focusables(self.more_options.actions), self.more_options.close_button)
            controller_focus.grab(first)
        else:
            self.more_popup.set_sensitive(False)
            self.more_popup.set_reveal_child(False)
            self.hide_closed_more_options(self.more_popup)
            if self.more_restore_focus.get_mapped() and self.more_restore_focus.is_sensitive():
                controller_focus.grab(self.more_restore_focus)
        self.feedback.play("confirm" if opened else "back")

    def update_save_hint(self):
        if SAVE_STATES_AVAILABLE:
            message = ("Na edição PAL, salve no cartão de memória." if self.library.is_pal
                       else "Durante o jogo: F5 salva rápido · F8 carrega · F1 gerencia estados.")
            self.play_button.set_tooltip_text(tr(message))

    def controls(self):
        page=box(spacing=18)
        page.pack_start(label(tr("Controles"), "section-title"),False,False,0)
        page.pack_start(label(tr("F1 ou Select + Start abre o menu. F3 ou L3 + R3 abre a confirmação para fechar o jogo."),"muted",wrap=True),False,False,0)
        editors = Gtk.Box(spacing=8, homogeneous=True)
        edit=style(Gtk.Button(label=tr("Personalizar teclado e mouse…")),"secondary")
        edit.connect("clicked", self.configure_desktop_input)
        editors.pack_start(edit, True, True, 0)
        self.controller_button = style(Gtk.Button(label=tr("Configurar meu controle…")), "secondary")
        self.controller_button.connect("clicked", self.configure_controller)
        editors.pack_start(self.controller_button, True, True, 0)
        page.pack_start(editors, False, False, 0)
        self.controller_detection = label("", "status", wrap=True)
        page.pack_start(self.controller_detection, False, False, 0)
        self.controller_status = label("", "muted", wrap=True)
        page.pack_start(self.controller_status, False, False, 0)
        self.stick_deadzone_panel = box(spacing=8, classes=("panel", "graphics-panel"))
        self.stick_deadzone_panel.pack_start(label(tr("Zona morta dos analógicos"), "panel-title"), False, False, 0)
        self.stick_deadzones = {}
        self.syncing_stick_deadzones = False
        for key, title in (("left_stick_deadzone", "Analógico esquerdo (%)"),
                           ("right_stick_deadzone", "Analógico direito (%)")):
            row = box(Gtk.Orientation.HORIZONTAL, spacing=8)
            spin = Gtk.SpinButton.new_with_range(0, MAX_STICK_DEADZONE, 1)
            spin.set_numeric(True)
            spin.get_accessible().set_name(tr(title))
            spin.connect("value-changed", lambda control, name=key:
                         self.save_stick_deadzones({name: control.get_value_as_int()}))
            row.pack_start(label(tr(title)), False, False, 0)
            row.pack_end(spin, False, False, 0)
            self.stick_deadzone_panel.pack_start(row, False, False, 0)
            self.stick_deadzones[key] = spin
        self.reset_stick_deadzones = style(Gtk.Button(label=tr("Restaurar zonas mortas padrão")), "secondary")
        self.reset_stick_deadzones.set_halign(Gtk.Align.START)
        self.reset_stick_deadzones.connect("clicked", lambda *_: self.save_stick_deadzones(
            dict.fromkeys(STICK_DEADZONES)))
        self.stick_deadzone_panel.pack_start(self.reset_stick_deadzones, False, False, 0)
        self.stick_deadzone_panel.pack_start(label(tr("O padrão do port é 18%. Os ajustes no controle físico valem na próxima abertura do jogo."),
                                                 "muted", wrap=True), False, False, 0)
        page.pack_start(self.stick_deadzone_panel, False, False, 0)
        self.refresh_stick_deadzones()
        self.keyboard_summary = label("", "muted", wrap=True)
        page.pack_start(self.keyboard_summary,False,False,0)
        self.refresh_keyboard_summary()
        if SAVE_STATES_AVAILABLE:
            page.pack_start(label(tr("F5 · Salvar estado rápido    /    F8 · Carregar estado rápido\nF1 · Gerenciar estados, configurações e sair    /    F11 · Tela cheia"), "small", wrap=True),False,False,0)
        page.pack_start(Gtk.Box(),True,True,0)
        return page

    def refresh_stick_deadzones(self):
        self.syncing_stick_deadzones = True
        try:
            values = preferences(self.library.directory)
            for key, spin in self.stick_deadzones.items():
                value = values.get(key)
                spin.set_value(DEFAULT_STICK_DEADZONE if value is None else value)
            self.reset_stick_deadzones.set_sensitive(any(key in values for key in self.stick_deadzones))
        finally:
            self.syncing_stick_deadzones = False

    def save_stick_deadzones(self, values):
        if self.syncing_stick_deadzones or self.busy or self.process or self.controller_process:
            return
        try:
            self.library.apply_launcher_settings(values)
        except (OSError, ValueError) as exc:
            self.error(tr("Não foi possível salvar as configurações"), str(exc))
        self.refresh_stick_deadzones()

    def refresh_keyboard_summary(self):
        from controls import Controls, binding_label
        values = Controls(self.library).load()
        def keys(*names):
            return " / ".join(binding_label(values[name]) for name in names)
        rows = (
            (("move_up", "move_left", "move_down", "move_right"), tr("Movimentar")),
            (("jump",), tr("Pular")), (("attack",), tr("Atacar")), (("grab",), tr("Agarrar")),
            (("action",), tr("Ação / luz da espada")), (("weapon_left", "weapon_right"), tr("Trocar arma")),
            (("horse",), "Agro"), (("look", "camera_reset"), "L1 / L2"), (("crouch",), "R2"),
            (("start", "select"), "Start / Select"),
            (("confirm", "cancel"), tr("Confirmar / voltar nos menus")),
        )
        summary = [f"{keys(*names)}  ·  {action}" for names, action in rows]
        self.keyboard_summary.set_text("\n".join((
            summary[0], "    |    ".join(summary[1:4]), "    |    ".join(summary[4:7]),
            "    |    ".join(summary[7:10]), summary[10],
            tr("Mouse  ·  Câmera") if values["mouse_camera"] else tr("Câmera pelo mouse desativada"),
        )))

    def configure_desktop_input(self, *_):
        if self.busy or self.process:
            self.error(tr("Feche o jogo"), tr("O perfil será aplicado na próxima abertura do jogo."))
            return
        from controls_dialog import ControlsDialog
        dialog = ControlsDialog(self.window, self.library, connect_feedback=self.connect_dialog_feedback)
        dialog.connect("destroy", lambda *_: self.refresh_keyboard_summary())
        dialog.show_all()

    def configure_controller(self, *_):
        if self.busy or self.process or self.controller_process:
            self.controller_status.set_text(tr("Feche o jogo antes de configurar o controle."))
            return
        from pipeline import compiler_tool
        tool = compiler_tool(self.library.program, "sotc-input-tool")
        if not tool.is_file():
            self.error(tr("Atualize o pacote"), tr("A ferramenta de configuração não está neste pacote."))
            return
        profile = self.library.directory / "controllers/gamecontrollerdb.txt"
        profile.parent.mkdir(parents=True, exist_ok=True)
        self.gamepad.suspend()
        try:
            with (self.library.directory / "last-controller.log").open("w") as log:
                self.controller_process = subprocess.Popen([str(tool), "--output", str(profile),
                    "--language", self.preferences["language"]],
                    env=self.library.game_environment(), stdout=log, stderr=subprocess.STDOUT)
        except OSError as exc:
            self.error(tr("Não foi possível configurar o controle"), str(exc))
            return
        self.controller_button.set_sensitive(False)
        self.refresh_prepare_controls()
        self.controller_status.set_text(tr("Siga as instruções na janela de configuração."))
        GLib.timeout_add(250, self.watch_controller)

    def watch_controller(self):
        code = self.controller_process.poll()
        if code is None:
            return True
        self.controller_process = None
        self.refresh_prepare_controls()
        self.controller_button.set_sensitive(True)
        if code == 3:
            self.controller_status.set_text(tr("Controle reconhecido automaticamente. Os botões padrão estão prontos para jogar."))
        elif code == 4:
            self.controller_status.set_text(tr("Mapeamento personalizado removido. O jogo usará o automático, quando disponível."))
        elif code == 0:
            self.controller_status.set_text(tr("Perfil salvo. Ele será usado na próxima abertura do jogo."))
        else:
            self.controller_status.set_text(tr("Configuração não concluída. Os perfis anteriores foram preservados."))
        return False

    def graphics_page(self):
        page = box(spacing=20)
        page.pack_start(label(tr("Gráficos"), "section-title"),False,False,0)
        page.pack_start(label(tr("Escolha como jogar. As mudanças serão usadas na próxima abertura do jogo."),"muted",wrap=True),False,False,0)
        panel = box(spacing=16,classes=("panel","graphics-panel"))
        panel.pack_start(label(tr("Tela e proporção"), "panel-title"),False,False,0)
        api_row = box(spacing=6)
        api_row.pack_start(label(tr("API gráfica"), "muted"), False, False, 0)
        self.graphics_api = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, name in zip(GRAPHICS_APIS, (tr("Automático"), "OpenGL", tr("Vulkan · experimental"))):
            self.graphics_api.append(mode, name)
        self.graphics_api.connect("changed", self.save_renderer, "graphics_api", GRAPHICS_APIS)
        api_row.pack_start(self.graphics_api, False, False, 0)
        api_row.pack_start(label(tr("Automático usa OpenGL. Vulkan requer a edição USA e um driver compatível. Se Vulkan não puder iniciar, o jogo usa OpenGL."),
                                 "muted", wrap=True), False, False, 0)
        panel.pack_start(api_row, False, False, 0)
        self.pal_renderer_row = box(spacing=6)
        self.pal_renderer_row.pack_start(label(tr("Renderizador PAL"), "muted"), False, False, 0)
        self.pal_renderer = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, name in zip(PAL_RENDERERS, ("Automático", "Nativo · experimental", "GS · compatibilidade")):
            self.pal_renderer.append(mode, tr(name))
        self.pal_renderer.connect("changed", self.save_renderer, "pal_renderer", PAL_RENDERERS)
        self.pal_renderer_row.pack_start(self.pal_renderer, False, False, 0)
        self.pal_renderer_row.show_all()
        self.pal_renderer_row.set_no_show_all(True)
        panel.pack_start(self.pal_renderer_row, False, False, 0)
        self.fullscreen = style(Gtk.ComboBoxText(),"graphics-select")
        for text in (tr("Janela redimensionável"), tr("Tela cheia · resolução do monitor")):
            self.fullscreen.append_text(text)
        panel.pack_start(self.fullscreen,False,False,0)
        aspect_options = Gtk.ListStore(str, bool)
        self.aspect = style(Gtk.ComboBox.new_with_model(aspect_options), "graphics-select")
        aspect_text = Gtk.CellRendererText()
        self.aspect.pack_start(aspect_text, True)
        self.aspect.add_attribute(aspect_text, "text", 0)
        self.aspect.add_attribute(aspect_text, "sensitive", 1)
        for text in (tr("Original 4:3 · preservar proporção"), tr("Esticar · preencher a tela"), tr("Pixels · escala inteira"),
                     tr("Tela larga adaptável")):
            aspect_options.append([text, True])
        panel.pack_start(self.aspect,False,False,0)
        scan_row = box(spacing=6)
        scan_row.pack_start(label(tr("Modo de varredura do jogo"), "muted"), False, False, 0)
        self.scan_mode = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, description in zip(SCAN_MODES, ("Padrão do jogo", "Entrelaçado", "Progressivo")):
            self.scan_mode.append(mode, tr(description))
        self.scan_mode.connect("changed", self.save_renderer, "scan_mode", SCAN_MODES)
        scan_row.pack_start(self.scan_mode, False, False, 0)
        panel.pack_start(scan_row, False, False, 0)
        panel.pack_start(label(tr("Resolução da janela"), "muted"), False, False, 0)
        self.window_resolution = style(Gtk.ComboBoxText(), "graphics-select")
        self.window_resolution.append_text(tr("Automática"))
        for width, height in WINDOW_RESOLUTIONS:
            self.window_resolution.append_text(f"{width} × {height}")
        panel.pack_start(self.window_resolution, False, False, 0)
        self.fsr = Gtk.CheckButton(label=tr("Ativar upscaling AMD FSR 1"))
        panel.pack_start(self.fsr, False, False, 0)
        self.show_fps = Gtk.CheckButton(label=tr("Mostrar FPS"))
        self.show_fps.connect("toggled", self.save_fps)
        panel.pack_start(self.show_fps, False, False, 0)
        for key, title in (("vsync", "Sincronização vertical (VSync)"),
                           ("cap30", "Limitar a 30 fps")):
            panel.pack_start(self.game_option(key, title), False, False, 0)
        panel.pack_start(self.game_option("frame_generation", "Geração de quadros", choices=FRAME_GENERATION),
                         False, False, 0)
        panel.pack_start(label(tr("Perfil gráfico"), "muted"), False, False, 0)
        self.quality_profile = style(Gtk.ComboBoxText(), "graphics-select")
        for profile_id, name in GRAPHICS_PROFILES + LEGACY_PROFILES:
            self.quality_profile.append(profile_id, tr(name))
        self.quality_profile.append("4", tr("Personalizado"))
        self.quality_profile.connect("changed", self.save_quality_profile)
        panel.pack_start(self.quality_profile, False, False, 0)
        self.quality_help = label("", "muted", wrap=True)
        panel.pack_start(self.quality_help, False, False, 0)
        self.display_panel = panel
        self.window_resolution.connect("changed", self.save_graphics)
        self.fsr.connect("toggled", self.save_graphics)
        self.fullscreen.connect("changed", self.save_graphics)
        self.aspect.connect("changed", self.save_graphics)
        panel.pack_start(label(tr("F11 alterna entre janela e tela cheia. Tela larga adapta a câmera à proporção da tela e preserva a forma da interface."),"muted",wrap=True),False,False,0)
        page.pack_start(panel,False,False,0)
        page.pack_start(self.advanced_game_graphics(), False, False, 0)
        self.refresh_graphics()
        panel = box(spacing=15,classes=("panel","graphics-panel"))
        panel.pack_start(label(tr("Shaders e filtros"), "panel-title"),False,False,0)
        panel.pack_start(label(tr("Importe um fragment shader GLSL 330 (.frag, .fs ou .glsl).\nO filtro atua sobre a imagem final."),"muted",wrap=True),False,False,0)
        self.shader_status = label("", "status",wrap=True)
        panel.pack_start(self.shader_status,False,False,0)
        actions = box(Gtk.Orientation.HORIZONTAL,10)
        self.shader_import = style(Gtk.Button(label=tr("Importar shader…")),"secondary")
        self.shader_import.connect("clicked",self.choose_shader)
        actions.pack_start(self.shader_import,False,False,0)
        self.shader_hd = style(Gtk.Button(label=tr("Usar Nitidez HD")),"secondary")
        self.shader_hd.connect("clicked",lambda *_: self.import_shader(assets_directory()/"shaders/nitidez-hd.frag"))
        actions.pack_start(self.shader_hd,False,False,0)
        self.shader_clear = style(Gtk.Button(label=tr("Desativar")),"secondary")
        self.shader_clear.connect("clicked",self.clear_shader)
        actions.pack_start(self.shader_clear,False,False,0)
        panel.pack_start(actions,False,False,0)
        template = style(Gtk.Button(label=tr("Abrir modelo de shader ↗")),"link")
        template.set_halign(Gtk.Align.START); template.connect("clicked",self.open_shader_template)
        panel.pack_start(template,False,False,0)
        self.video_panel = panel
        self.refresh_shader()
        page.pack_start(panel,False,False,0)
        page.pack_start(label(tr("Shaders são copiados para a biblioteca e validados no seu driver.\nDepois da importação, você pode mover o arquivo original."),"muted",wrap=True),False,False,0)
        return page

    def game_option(self, key, title, *, choices=None, step=None):
        title = tr(title)
        if choices is None and step is None:
            widget = Gtk.CheckButton(label=title)
            widget.connect("toggled", lambda control: self.save_game_option(key, int(control.get_active())))
            row = widget
        else:
            row = box(spacing=5)
            row.pack_start(label(title, "muted"), False, False, 0)
            if choices is not None:
                widget = style(Gtk.ComboBoxText(), "graphics-select")
                if not isinstance(choices, dict):
                    choices = dict(enumerate(choices))
                for value, choice in choices.items():
                    widget.append(str(value), tr(choice))
                widget.connect("changed", lambda control: self.save_game_option(key, int(control.get_active_id())))
            else:
                _, lower, upper = GAME_SETTINGS[key]
                widget = Gtk.SpinButton.new_with_range(lower, upper, step)
                widget.set_digits(0 if step == 1 else 2)
                widget.connect("value-changed", lambda control: self.save_game_option(key, control.get_value()))
            row.pack_start(widget, False, False, 0)
        widget.get_accessible().set_name(title)
        self.game_option_widgets[key] = widget
        return row

    def advanced_game_graphics(self):
        panel = box(spacing=10, classes=("panel", "graphics-panel"))
        panel.pack_start(label(tr("Qualidade individual"), "panel-title"), False, False, 0)
        for key, title, choices in (
            ("texture_filter", "Filtro de texturas", ("Mais próximo", "Bilinear", "Trilinear",
                                                      "Anisotrópico 2×", "Anisotrópico 4×",
                                                      "Anisotrópico 8×", "Anisotrópico 16×")),
            ("model_detail", "Detalhe dos modelos", ("Escolha do jogo", "Mais detalhado", "Máximo")),
            ("water_detail", "Detalhe da água", ("Original", "512 px", "1024 px")),
        ):
            panel.pack_start(self.game_option(key, title, choices=choices), False, False, 0)
        panel.pack_start(self.game_option("render_scale", "Resolução interna (×)", step=0.5), False, False, 0)
        panel.pack_start(self.game_option("fxaa", "Suavização de bordas (FXAA)"), False, False, 0)
        panel.pack_start(label(tr("Efeitos do renderizador"), "panel-title"), False, False, 0)
        for key, title in (
            ("exact_alpha", "Transparências precisas"), ("bloom", "Bloom"),
            ("vertex_fog", "Névoa por distância"), ("smooth_fog", "Névoa suave"), ("zfog", "Névoa de profundidade"),
            ("glow", "Brilho das cenas"), ("dof", "Profundidade de campo"),
            ("shadows", "Sombras"), ("particles", "Partículas"),
            ("screen_blur", "Borrão de tela"), ("feedback", "Rastro de movimento"),
            ("reflections", "Reflexos"), ("refraction", "Refração da água"),
        ):
            panel.pack_start(self.game_option(key, title), False, False, 0)
        for key, title, step in (
            ("fog_amount", "Quantidade de névoa", 0.05), ("bloom_strength", "Força do bloom", 0.02),
            ("bloom_rounds", "Rodadas de bloom", 1), ("bloom_spread", "Espalhamento do bloom", 0.1),
        ):
            panel.pack_start(self.game_option(key, title, step=step), False, False, 0)
        return panel

    def sync_game_option(self, key, value):
        widget = self.game_option_widgets[key]
        if isinstance(widget, Gtk.SpinButton):
            widget.set_value(value)
        elif isinstance(widget, Gtk.ComboBoxText):
            widget.set_active_id(str(int(value)))
        else:
            widget.set_active(int(value))

    def save_game_option(self, key, value):
        if self.busy or self.process or self.controller_process or getattr(self, "syncing_display", False):
            return
        try:
            self.graphics.save_game_setting(key, value)
        except (OSError, ValueError) as exc:
            self.error(tr("Não foi possível salvar as configurações"), str(exc))
        self.refresh_graphics()

    def save_graphics(self,*_):
        if self.busy or self.process or getattr(self, "syncing_display", False):
            return
        mode = self.aspect.get_active()
        if mode == WIDESCREEN_MODE and self.library.is_pal and self.graphics.display()[1] != mode:
            self.refresh_graphics()
            return
        try:
            self.graphics.save_display(self.fullscreen.get_active() == 1, mode,
                                       window=self.window_resolution.get_active(), fsr=self.fsr.get_active())
        except OSError as exc:
            self.error(tr("Não foi possível salvar a imagem"),str(exc))

    def save_renderer(self, combo, key, modes):
        if self.busy or self.process or getattr(self, "syncing_display", False):
            return
        selected = combo.get_active_id()
        if selected not in modes:
            return
        values = {**preferences(self.library.directory), key: selected}
        try:
            atomic_json(self.library.directory / PREFERENCES, values)
        except OSError as exc:
            self.refresh_graphics()
            self.error(tr("Não foi possível salvar a imagem"), str(exc))
        else:
            self.preferences = values
            self.refresh_graphics()

    def save_fps(self, checkbox):
        if self.busy or self.process or getattr(self, "syncing_display", False):
            return
        try:
            self.graphics.save_fps(checkbox.get_active())
        except OSError as exc:
            self.refresh_graphics()
            self.error(tr("Não foi possível salvar a imagem"), str(exc))

    def refresh_graphics(self):
        fullscreen, mode = self.graphics.display()
        window, fsr = self.graphics.upscaling()
        self.syncing_display = True
        try:
            selected_preferences = preferences(self.library.directory)
            self.graphics_api.set_active_id(selected_preferences["graphics_api"])
            self.scan_mode.set_active_id(selected_preferences["scan_mode"])
            pal = self.library.is_pal
            self.pal_renderer_row.set_visible(pal)
            if pal:
                self.pal_renderer.set_active_id(selected_preferences["pal_renderer"])
            widescreen = "Tela larga · indisponível no PAL" if pal else "Tela larga adaptável"
            self.aspect.get_model()[WIDESCREEN_MODE] = [tr(widescreen), not pal]
            self.fullscreen.set_active(int(fullscreen))
            self.aspect.set_active(mode)
            self.window_resolution.set_active(window)
            self.fsr.set_active(fsr)
            self.show_fps.set_active(self.graphics.fps_enabled())
            native = not pal or selected_preferences["pal_renderer"] != "gs"
            values = self.graphics.game_settings()
            for key, widget in self.game_option_widgets.items():
                self.sync_game_option(key, values[key])
                available_without_native = key in ("vsync", "cap30", "fxaa", "exact_alpha")
                widget.set_sensitive(native or available_without_native)
                widget.set_tooltip_text(None if native or available_without_native else tr("Requer renderizador nativo"))
            self.quality_profile.set_active_id(self.graphics.quality_profile())
            self.quality_profile.set_sensitive(native)
            self.quality_help.set_text(tr(
                "A qualidade individual usa as mesmas configurações do menu F1."
                if native else "O FXAA também funciona com o renderizador GS."))
        finally:
            self.syncing_display = False

    def save_quality_profile(self, combo):
        if self.busy or self.process or getattr(self, "syncing_display", False):
            return
        profile = combo.get_active_id()
        if profile == "4":
            active = self.graphics.quality_profile()
            if active != profile:
                self.syncing_display = True
                combo.set_active_id(active)
                self.syncing_display = False
            return
        try:
            self.graphics.save_quality_profile(profile)
        except OSError as exc:
            self.error(tr("Não foi possível salvar a imagem"), str(exc))
        self.refresh_graphics()

    def refresh_shader(self):
        shader = self.graphics.selected()
        self.shader_status.set_text("●  " + (tr("Ativo: {name}").format(name=shader.stem.rsplit("-",1)[0]) if shader else tr("Imagem original · sem shader")))
        self.shader_clear.set_sensitive(bool(shader))

    def clear_shader(self,*_):
        try:
            self.graphics.clear(); self.refresh_shader()
        except OSError as exc:
            self.error(tr("Não foi possível desativar o shader"),str(exc))

    def textures_page(self):
        page = box(spacing=18)
        page.pack_start(label(tr("Mods de textura"), "section-title"), False, False, 0)
        panel = self.texture_panel = box(spacing=14, classes=("panel", "graphics-panel"))
        panel.pack_start(label(tr("Pacote de texturas"), "panel-title"), False, False, 0)
        panel.pack_start(label(tr("Na edição USA, selecione a pasta do pacote. Para pacotes do PCSX2, use um texture-map.json pronto ou faça o pareamento com os PNGs originais das duas versões. As mudanças valem na próxima abertura."),
                               "muted", wrap=True), False, False, 0)
        self.texture_status = label("", "status", wrap=True)
        panel.pack_start(self.texture_status, False, False, 0)
        actions = box(Gtk.Orientation.HORIZONTAL, 10)
        self.texture_choose = style(FocusButton(label=tr("Selecionar pasta…")), "secondary")
        self.texture_choose.connect("clicked", self.choose_texture_pack)
        actions.pack_start(self.texture_choose, False, False, 0)
        self.texture_clear = style(FocusButton(label=tr("Desativar pacote")), "secondary")
        self.texture_clear.connect("clicked", self.clear_texture_pack)
        actions.pack_start(self.texture_clear, False, False, 0)
        panel.pack_start(actions, False, False, 0)
        self.texture_export_map = style(FocusButton(label=tr("Exportar mapa…")), "secondary")
        self.texture_export_map.set_no_show_all(True)
        self.texture_export_map.set_halign(Gtk.Align.START)
        self.texture_export_map.set_tooltip_text(tr("Compartilhe o pareamento para usar o pacote sem os PNGs originais."))
        self.texture_export_map.connect("clicked", self.export_texture_map)
        panel.pack_start(self.texture_export_map, False, False, 0)
        panel.pack_start(Gtk.Separator(), False, False, 0)
        panel.pack_start(label(tr("Criar um mod"), "panel-title"), False, False, 0)
        panel.pack_start(label(tr("Exporte os PNGs originais, edite as imagens e mantenha os nomes e a proporção. Cada sessão exporta até 512 MiB."),
                               "muted", wrap=True), False, False, 0)
        self.texture_export = Gtk.CheckButton(label=tr("Exportar texturas durante o jogo"))
        self.texture_export.set_active(self.texture_mods.preferences()[1])
        self.texture_export.connect("toggled", self.toggle_texture_export)
        panel.pack_start(self.texture_export, False, False, 0)
        folder = style(FocusButton(label=tr("Abrir pasta de exportação ↗")), "link")
        folder.set_halign(Gtk.Align.START)
        folder.connect("clicked", self.open_texture_exports)
        panel.pack_start(folder, False, False, 0)
        page.pack_start(panel, False, False, 0)
        self.refresh_texture_pack()
        return page

    def choose_texture_folder(self, title, accept):
        dialog = Gtk.FileChooserDialog(title=title, parent=self.window,
                                       action=Gtk.FileChooserAction.SELECT_FOLDER)
        dialog.add_buttons(tr("Cancelar"), Gtk.ResponseType.CANCEL, accept, Gtk.ResponseType.OK)
        dialog.set_default_response(Gtk.ResponseType.OK)
        self.configure_file_chooser(dialog)
        folder = dialog.get_filename() if dialog.run() == Gtk.ResponseType.OK else None
        dialog.destroy()
        return folder

    def choose_texture_pack(self, *_):
        folder = self.choose_texture_folder(tr("Selecionar pasta de texturas"), tr("Ativar pacote"))
        if folder:
            self.import_texture_pack(folder)

    def import_texture_pack(self, folder, dumps=None):
        self.texture_importing = True
        self.refresh_texture_pack()

        def worker():
            try:
                self.texture_mods.set_pack(folder, pcsx2_dumps=dumps)
            except (OSError, ValueError, RuntimeError) as error:
                GLib.idle_add(self.texture_pack_imported, folder, dumps, error)
            else:
                GLib.idle_add(self.texture_pack_imported, folder, dumps, None)

        threading.Thread(target=worker, daemon=False).start()

    def texture_pack_imported(self, folder, dumps, error):
        self.texture_importing = False
        if self.disposed or self.closing:
            return
        self.refresh_texture_pack()
        if isinstance(error, MissingTextureDumps) and dumps is None:
            selected = self.choose_texture_folder(str(error), tr("Usar pasta"))
            if selected:
                self.import_texture_pack(folder, selected)
        elif error:
            self.error(tr("O pacote de texturas não foi ativado"), str(error))

    def refresh_texture_pack(self):
        folder, _ = self.texture_mods.preferences()
        state = self.texture_mods.state()
        cache = self.texture_mods.active_cache(state)
        can_export_map = bool(folder and folder.is_dir() and self.texture_mods.exportable_map(state))
        self.texture_status.set_tooltip_text(str(folder) if folder else None)
        self.texture_choose.set_sensitive(not self.texture_importing)
        self.texture_export.set_sensitive(not self.texture_importing)
        if self.texture_importing:
            self.texture_status.set_text(tr("Conferindo pacote de texturas…"))
        elif self.library.is_pal:
            self.texture_status.set_text(tr("A edição PAL usa as texturas originais."))
        elif folder:
            text = tr("Pacote selecionado · {name}") if folder.is_dir() else tr("Pasta indisponível: {name}")
            detail = text.format(name=folder.name)
            if cache and "report" in cache:
                detail += "\n" + report_text(cache["report"])
            self.texture_status.set_text(detail)
        else:
            self.texture_status.set_text(tr("Texturas originais"))
        self.texture_clear.set_sensitive(folder is not None and not self.texture_importing)
        self.texture_export_map.set_visible(can_export_map and not self.library.is_pal)
        self.texture_export_map.set_sensitive(not self.texture_importing)

    def export_texture_map(self, *_):
        folder, _ = self.texture_mods.preferences()
        dialog = Gtk.FileChooserDialog(title=tr("Exportar mapa de texturas"), parent=self.window,
                                       action=Gtk.FileChooserAction.SAVE)
        dialog.add_buttons(tr("Cancelar"), Gtk.ResponseType.CANCEL, tr("Exportar"), Gtk.ResponseType.OK)
        dialog.set_default_response(Gtk.ResponseType.OK)
        dialog.set_current_folder(str(folder))
        dialog.set_current_name("texture-map.json")
        dialog.set_do_overwrite_confirmation(True)
        self.configure_file_chooser(dialog)
        destination = dialog.get_filename() if dialog.run() == Gtk.ResponseType.OK else None
        dialog.destroy()
        if destination:
            try:
                self.texture_mods.export_map(destination)
                self.refresh_texture_pack()
                self.texture_status.set_text(self.texture_status.get_text() + "\n" + tr(
                    "Mapa salvo. Para reutilizá-lo, coloque o texture-map.json na mesma pasta do pacote."))
            except (OSError, ValueError) as exc:
                self.error(tr("Não foi possível exportar o mapa de texturas"), str(exc))

    def clear_texture_pack(self, *_):
        try:
            self.texture_mods.set_pack(None)
            self.refresh_texture_pack()
        except OSError as exc:
            self.error(tr("Não foi possível salvar as configurações"), str(exc))

    def toggle_texture_export(self, button):
        try:
            self.texture_mods.set_export(button.get_active())
        except OSError as exc:
            button.handler_block_by_func(self.toggle_texture_export)
            button.set_active(self.texture_mods.preferences()[1])
            button.handler_unblock_by_func(self.toggle_texture_export)
            self.error(tr("Não foi possível salvar as configurações"), str(exc))

    def open_texture_exports(self, *_):
        try:
            self.texture_mods.exports.mkdir(parents=True, exist_ok=True)
            self.open_desktop_path(self.texture_mods.exports)
        except OSError as exc:
            self.error(tr("Não foi possível abrir a pasta"), str(exc))

    def settings_page(self):
        page = box(spacing=18)
        self.settings_header = box(spacing=5, classes=("settings-header",))
        title = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        caption = label(tr("Configurações do launcher"), "section-title")
        caption.set_ellipsize(Pango.EllipsizeMode.END)
        title.pack_start(caption, True, True, 0)
        self.preferences_status = label("", "status", wrap=True)
        self.apply_settings_button = style(FocusButton(label=tr("Aplicar")), "play")
        self.apply_settings_button.set_valign(Gtk.Align.CENTER)
        self.apply_settings_button.connect("clicked", self.apply_preferences)
        title.pack_end(self.apply_settings_button, False, False, 0)
        self.settings_header.pack_start(title, False, False, 0)
        self.settings_header.pack_start(self.preferences_status, False, False, 0)
        page.pack_start(self.portable_settings(), False, False, 0)
        preferences_panel = box(spacing=12, classes=("panel", "graphics-panel"))
        preferences_panel.pack_start(label(tr("Idioma do launcher"), "panel-title"), False, False, 0)
        self.language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for code, name in LANGUAGES.items():
            self.language_choice.append(code, name)
        self.language_choice.set_active_id(self.preferences["language"])
        preferences_panel.pack_start(self.language_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("Idioma do menu F1"), "panel-title"), False, False, 0)
        self.menu_language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for code, name in MENU_LANGUAGES.items():
            self.menu_language_choice.append(code, tr(name) if code == "0" else name)
        self.menu_language_choice.set_active_id(self.graphics.menu_language())
        preferences_panel.pack_start(self.menu_language_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("Idioma da campanha"), "panel-title"), False, False, 0)
        self.campaign_language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        preferences_panel.pack_start(self.campaign_language_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("A edição importada determina os idiomas. A escolha vale na próxima abertura do jogo."), "muted", wrap=True), False, False, 0)
        preferences_panel.pack_start(label(tr("Ícones dos botões no jogo"), "panel-title"), False, False, 0)
        self.prompts_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, text in (("auto", tr("Automático · último dispositivo usado")),
                           ("playstation", "PlayStation  ✕ ○ □ △"),
                           ("xbox", "Xbox  A B X Y"),
                           ("keyboard", tr("Teclado e mouse"))):
            self.prompts_choice.append(mode, text)
        self.prompts_choice.set_active_id(self.preferences["button_prompts"])
        preferences_panel.pack_start(self.prompts_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("No modo Automático, os ícones acompanham o último dispositivo usado durante o jogo. Os atalhos de teclado respeitam seu perfil de controles. A escolha do modo vale na próxima abertura do jogo."), "muted", wrap=True), False, False, 0)
        preferences_panel.pack_start(label(tr("Os ícones personalizados usam as texturas da edição americana original. A edição PAL e as imagens fixas de alguns tutoriais mantêm os ícones do disco."), "muted", wrap=True), False, False, 0)
        preferences_panel.pack_start(label(tr("Assistências (cheats)"), "panel-title"), False, False, 0)
        self.health_choice = style(Gtk.CheckButton(label=tr("Vida infinita")), "sound-option")
        self.health_choice.set_active(self.preferences["infinite_health"])
        preferences_panel.pack_start(self.health_choice, False, False, 0)
        self.grip_choice = style(Gtk.CheckButton(label=tr("Resistência infinita")), "sound-option")
        self.grip_choice.set_active(self.preferences["infinite_grip"])
        preferences_panel.pack_start(self.grip_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("Disponíveis na edição USA. Desligadas por padrão. Aplicadas na próxima abertura do jogo."), "muted", wrap=True), False, False, 0)
        self.sound_choice = style(Gtk.CheckButton(label=tr("Sons da interface")), "sound-option")
        self.sound_choice.set_active(self.preferences["ui_sounds"])
        preferences_panel.pack_start(self.sound_choice, False, False, 0)
        preferences_panel.pack_start(label(tr("Volume do jogo"), "panel-title"), False, False, 0)
        self.volume_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for index in range(11):
            self.volume_choice.append_text(f"{index * 10}%")
        preferences_panel.pack_start(self.volume_choice, False, False, 0)
        page.pack_start(preferences_panel, False, False, 0)
        for control in (self.language_choice, self.menu_language_choice, self.campaign_language_choice,
                        self.prompts_choice, self.volume_choice):
            control.connect("changed", self.settings_changed)
        for control in (self.health_choice, self.grip_choice, self.sound_choice):
            control.connect("toggled", self.settings_changed)
        self.reset_settings_form()
        return page

    def portable_settings(self):
        panel = box(spacing=8, classes=("panel", "graphics-panel"))
        row = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        row.pack_start(label(tr("Modo portátil"), "panel-title"), True, True, 0)
        if self.library.has_data_override:
            detail = tr("A pasta de dados desta sessão foi definida externamente.")
        else:
            if self.library.portable_error:
                action = tr("Tentar novamente")
            else:
                action = tr("Desativar") if self.library.portable else tr("Ativar")
            button = style(FocusButton(label=action), "secondary")
            button.connect("clicked", self.toggle_portable)
            row.pack_end(button, False, False, 0)
            if self.library.appimage:
                detail = tr("Pasta no modo portátil") + ": " + str(self.library.portable_directory)
            else:
                detail = tr("Disco importado, saves, configurações e cache ficam em data, ao lado do launcher. Cada perfil mantém seus próprios dados.")
            if self.library.portable_error:
                detail = tr("O launcher está usando o perfil anterior. Você pode tentar novamente em Configurações.")
        panel.pack_start(row, False, False, 0)
        panel.pack_start(label(tr("Pasta de dados ativa") + ": " + str(self.library.directory),
                               "muted", wrap=True), False, False, 0)
        panel.pack_start(label(detail, "muted", wrap=True), False, False, 0)
        return panel

    def toggle_portable(self, *_):
        if self.busy or self.process or self.controller_process:
            self.error(tr("Feche o jogo"), tr("Feche o jogo ou termine a preparação antes de aplicar."))
            return
        if not self.can_leave_settings():
            return
        try:
            self.library.set_portable(not self.library.portable)
        except OSError as exc:
            self.error(tr("Não foi possível alterar o modo portátil"), str(exc))
            return
        self.restart_settings = True
        Gtk.main_quit()

    def updates_panel(self):
        panel = box(spacing=3, classes=("update-panel",))
        row = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        info = box(spacing=4)
        info.pack_start(label(tr("Atualizações"), "strip-title"), False, False, 0)
        self.update_status_label = label(tr("Versão instalada {version}").format(version=VERSION),
                                         "muted")
        self.update_status_label.set_ellipsize(Pango.EllipsizeMode.END)
        self.update_status_label.set_max_width_chars(28)
        info.pack_start(self.update_status_label, False, False, 0)
        row.pack_start(info, True, True, 0)
        self.check_button = self.icon_button("Verificar agora", "check-updates.png", self.check_updates,
                                             "secondary", "strip-action")
        self.check_button.set_valign(Gtk.Align.CENTER)
        row.pack_start(self.check_button, False, False, 0)
        panel.pack_start(row, False, False, 0)

        actions = box(Gtk.Orientation.HORIZONTAL, spacing=8)
        self.update_progress = Gtk.ProgressBar()
        self.update_progress.set_no_show_all(True)
        self.update_button = style(FocusButton(label=tr("Atualizar")), "play", "strip-action")
        self.update_button.set_valign(Gtk.Align.CENTER)
        self.update_button.set_no_show_all(True)
        self.update_button.connect("clicked", self.install_update)
        self.notes_button = style(FocusButton(label=tr("Notas da versão")), "secondary", "strip-action")
        self.notes_button.set_no_show_all(True)
        self.notes_button.connect("clicked", self.show_release_notes)
        actions.pack_end(self.update_button, False, False, 0)
        actions.pack_end(self.notes_button, False, False, 0)
        panel.pack_start(actions, False, False, 0)
        panel.pack_start(self.update_progress, False, False, 0)
        return panel

    def settings_values(self):
        return {"language": self.language_choice.get_active_id(),
                "button_prompts": self.prompts_choice.get_active_id(),
                "infinite_health": self.health_choice.get_active(),
                "infinite_grip": self.grip_choice.get_active(),
                "ui_sounds": self.sound_choice.get_active(),
                "f1_language": self.menu_language_choice.get_active_id(),
                "volume": self.volume_choice.get_active(),
                "campaign_language": (self.campaign_language_choice.get_active_id()
                                      if self.campaign_language_choice.get_sensitive() else None)}

    def reset_settings_form(self):
        self.syncing_settings = True
        try:
            self.preferences = preferences(self.library.directory)
            self.language_choice.set_active_id(self.preferences["language"])
            self.prompts_choice.set_active_id(self.preferences["button_prompts"])
            self.health_choice.set_active(self.preferences["infinite_health"])
            self.grip_choice.set_active(self.preferences["infinite_grip"])
            self.sound_choice.set_active(self.preferences["ui_sounds"])
            self.menu_language_choice.set_active_id(self.graphics.menu_language())
            self.volume_choice.set_active(int(self.graphics.game_settings()["volume"]))
            self.refresh_campaign_languages()
            self.saved_settings = self.settings_values()
        finally:
            self.syncing_settings = False
        self.settings_changed()

    def settings_changed(self, *_):
        if self.syncing_settings:
            return
        dirty = self.settings_values() != self.saved_settings
        self.apply_settings_button.set_sensitive(dirty)
        self.preferences_status.set_text(tr("Alterações não salvas") if dirty else "")

    def can_leave_settings(self):
        if self.discard_settings_dialog is not None:
            return False
        if self.menu_page is None or self.menu_page[0] != "settings" or self.settings_values() == self.saved_settings:
            return True
        focus = self.window.get_focus()
        dialog = self.discard_settings_dialog = Gtk.MessageDialog(
            transient_for=self.window, modal=True, destroy_with_parent=True,
            message_type=Gtk.MessageType.WARNING, buttons=Gtk.ButtonsType.NONE,
            text=tr("Alterações não salvas"))
        dialog.format_secondary_text(tr("Deseja sair das configurações sem salvar suas alterações?"))
        dialog.add_button(tr("Cancelar"), Gtk.ResponseType.CANCEL)
        dialog.add_button(tr("Descartar alterações"), Gtk.ResponseType.REJECT)
        dialog.set_default_response(Gtk.ResponseType.CANCEL)
        self.connect_dialog_feedback(dialog)
        try:
            discard = dialog.run() == Gtk.ResponseType.REJECT
        finally:
            dialog.destroy()
            self.discard_settings_dialog = None
        if discard:
            self.reset_settings_form()
        elif focus is not None and focus.get_mapped():
            controller_focus.grab(focus)
        return discard

    def apply_preferences(self, *_):
        if self.busy or self.process or self.controller_process:
            self.error(tr("Feche o jogo"), tr("Feche o jogo ou termine a preparação antes de aplicar."))
            return
        changes = {key: value for key, value in self.settings_values().items()
                   if self.saved_settings[key] != value}
        if not changes:
            return
        language_changed = "language" in changes
        try:
            self.library.apply_launcher_settings(changes)
        except (OSError, ValueError) as exc:
            self.error(tr("Não foi possível salvar as configurações"), str(exc))
            return
        self.reset_settings_form()
        self.restart_settings = language_changed
        self.feedback.set_enabled(self.preferences["ui_sounds"])
        if self.restart_settings:
            Gtk.main_quit()
        else:
            self.preferences_status.set_text(tr("Configurações salvas."))

    def periodic_check(self):
        self.check_updates()
        return True

    def check_updates(self, *_):
        if self.checking or self.updating:
            return False
        self.checking = True
        self.check_button.set_sensitive(False)
        self.update_status_label.set_tooltip_text(None)
        self.update_status_label.get_style_context().remove_class("ready")
        self.update_status_label.set_text(tr("Consultando o GitHub…"))

        def worker():
            try:
                if self.library.appimage:
                    result = check_for_update(VERSION, appimage=True)
                else:
                    result = check_for_update(VERSION)
            except Exception as exc:
                GLib.idle_add(self.update_checked, None, exc)
            else:
                GLib.idle_add(self.update_checked, result, None)
        threading.Thread(target=worker, daemon=True).start()
        return False

    def update_checked(self, result, error):
        if self.disposed:
            return False
        self.checking = False
        self.check_button.set_sensitive(True)
        if error:
            if isinstance(error, RateLimitedError):
                message = tr("O GitHub limitou as consultas. Tente mais tarde.")
            else:
                message = tr("Não foi possível consultar o GitHub. Tente novamente.")
            self.update_status_label.set_text(message)
            self.update_status_label.set_tooltip_text(str(error))
            return False
        self.update = result
        if result:
            self.update_status_label.set_text(tr("Versão {version} disponível.").format(version=result.version))
            action = "Baixar AppImage {version}" if self.library.appimage else "Atualizar para {version}"
            self.update_button.set_label(tr(action).format(version=result.version))
            self.update_button.show()
            self.notes_button.show()
        else:
            self.update_status_label.set_text(tr("O launcher já está atualizado."))
            self.update_status_label.get_style_context().add_class("ready")
            self.update_button.hide()
            self.notes_button.hide()
        return False

    def show_release_notes(self, *_):
        update = self.update
        if update is None:
            return
        dialog = Gtk.Dialog(title=tr("Notas da versão {version}").format(version=update.version),
                            transient_for=self.window, modal=True, destroy_with_parent=True)
        dialog.set_default_size(670, 445)
        dialog.add_button(tr("Abrir no GitHub"), Gtk.ResponseType.APPLY)
        close = dialog.add_button(tr("Fechar"), Gtk.ResponseType.CLOSE)
        self.connect_dialog_feedback(dialog)
        view = Gtk.TextView(editable=False, cursor_visible=False, wrap_mode=Gtk.WrapMode.WORD_CHAR,
                            left_margin=16, right_margin=16, top_margin=12, bottom_margin=12,
                            pixels_below_lines=3)
        buffer = view.get_buffer()
        buffer.set_text(tr("Carregando notas da versão…"))
        heading = buffer.create_tag("heading", weight=Pango.Weight.BOLD, scale=1.18)
        scroll = Gtk.ScrolledWindow()
        scroll.add(view)
        dialog.get_content_area().pack_start(scroll, True, True, 0)
        closed = threading.Event()
        dialog.connect("destroy", lambda *_: closed.set())

        def show_notes(notes):
            if closed.is_set():
                return False
            buffer.set_text("")
            for line in notes.splitlines(keepends=True):
                # Keep remote text untrusted. The full Markdown, media and
                # links remain available through the official release button.
                line = re.sub(r"\[([^\]\n]+)\]\(https://[^)\n]+\)", r"\1", line).replace("**", "")
                if title := re.match(r"^#{1,6}\s+(.*)", line):
                    buffer.insert_with_tags(buffer.get_end_iter(), title[1] + "\n", heading)
                else:
                    buffer.insert(buffer.get_end_iter(), "• " + line[2:] if line.startswith("- ") else line)
            return False

        def worker():
            try:
                notes = fetch_release_notes(update)
            except Exception:
                notes = tr("Não foi possível carregar as notas. Você pode abrir a versão no GitHub.")
            GLib.idle_add(show_notes, notes or tr("Esta versão não tem notas publicadas."))

        def respond(_dialog, response):
            if response == Gtk.ResponseType.APPLY:
                self.open_browser(update.release_url)
            else:
                dialog.destroy()

        dialog.connect("response", respond)
        dialog.show_all()
        close.grab_focus()
        threading.Thread(target=worker, daemon=True).start()

    def install_update(self, *_):
        if self.update is None or self.updating or self.checking:
            return
        if self.busy or self.process or self.controller_process:
            self.error(tr("Feche o jogo"), tr("Feche o jogo ou termine a preparação antes de atualizar."))
            return
        update = self.update
        if self.library.appimage:
            self.open_browser(update.url)
            return
        self.busy = self.updating = True
        self.refresh_prepare_controls()
        self.navigate("home")
        self.update_status_label.set_tooltip_text(None)
        for button in (self.update_button, self.check_button):
            button.set_sensitive(False)
        self.update_progress.set_fraction(0)
        self.update_progress.show()
        self.update_status_label.set_text(tr("Baixando a versão {version}…").format(version=update.version))

        def worker():
            try:
                stage = stage_update(self.library.program, self.library.directory, VERSION, update,
                                     lambda fraction: GLib.idle_add(self.update_downloaded, fraction))
                restart_with_update(stage, self.library.program, self.library.directory,
                                    VERSION, update.system, assets_directory(),
                                    preserve_data_override=self.library.has_data_override)
            except Exception as exc:
                GLib.idle_add(self.update_finished, str(exc))
            else:
                GLib.idle_add(self.update_finished, None)
        threading.Thread(target=worker, daemon=False).start()

    def update_downloaded(self, fraction):
        if fraction is None:
            self.update_progress.set_fraction(1)
            self.update_status_label.set_text(tr("Verificando e extraindo o pacote…"))
        else:
            self.update_progress.set_fraction(fraction)
        return False

    def update_finished(self, error):
        self.busy = self.updating = False
        self.refresh_prepare_controls()
        for button in (self.update_button, self.check_button):
            button.set_sensitive(True)
        self.update_progress.hide()
        if error is None or self.closing:
            Gtk.main_quit()
        else:
            self.update_status_label.set_text(tr("A atualização falhou"))
            self.error(tr("A atualização falhou"), error)
        return False

    def choose_shader(self,*_):
        if self.busy or self.process: return
        dialog=Gtk.FileChooserDialog(title=tr("Importar shader GLSL 330"),parent=self.window,action=Gtk.FileChooserAction.OPEN)
        dialog.add_buttons(tr("Cancelar"),Gtk.ResponseType.CANCEL,tr("Validar e importar"),Gtk.ResponseType.OK)
        dialog.set_default_response(Gtk.ResponseType.OK)
        selected=Gtk.FileFilter(); selected.set_name("Fragment shaders GLSL 330")
        for extension in ("frag","fs","glsl"):
            selected.add_pattern("*."+extension); selected.add_pattern("*."+extension.upper())
        dialog.add_filter(selected)
        self.configure_file_chooser(dialog)
        path = dialog.get_filename() if dialog.run()==Gtk.ResponseType.OK else None
        dialog.destroy()
        if path: self.import_shader(path)

    def import_shader(self,path):
        if self.busy or self.process: return
        self.busy=True; self.video_panel.set_sensitive(False)
        self.refresh_prepare_controls()
        self.play_button.set_sensitive(False); self.choose_button.set_sensitive(False)
        self.shader_status.set_text(tr("Validando o shader no seu driver…"))
        def worker():
            error=None
            try: self.graphics.import_shader(path)
            except Exception as exc: error=str(exc)
            GLib.idle_add(self.shader_imported,error)
        threading.Thread(target=worker,daemon=False).start()

    def shader_imported(self,error):
        self.busy=False; self.video_panel.set_sensitive(True)
        self.refresh_prepare_controls()
        self.play_button.set_sensitive(bool(self.library.disc)); self.choose_button.set_sensitive(True)
        if self.closing: Gtk.main_quit(); return False
        if error:
            self.refresh_shader()
            self.error(tr("Esse shader não foi ativado"),error)
        else: self.refresh_shader()
        return False

    def open_shader_template(self,*_):
        try:
            import shutil
            path=self.library.directory/"shaders/modelo.frag"; path.parent.mkdir(parents=True,exist_ok=True)
            if not path.exists(): shutil.copy2(assets_directory()/"shaders/modelo.frag",path)
            self.open_desktop_path(path)
        except (OSError,GLib.Error) as exc:
            self.error(tr("Não foi possível abrir o modelo"),str(exc))

    def about(self):
        page=box(spacing=23)
        page.pack_start(label(tr("Sobre o port"),"section-title"),False,False,0)
        page.pack_start(label(tr("Escolha seu disco uma vez. Nas próximas sessões, é só clicar em jogar."),"hero-subtitle",wrap=True),False,False,0)
        page.pack_start(label(tr("SUA ROM"), "eyebrow"),False,False,0)
        page.pack_start(label(tr("Compatível com SCUS-97472 (USA) e SCES-53326 (PAL). A primeira preparação compila seu disco localmente. Os próximos acessos reutilizam o cache da edição."),"muted",wrap=True),False,False,0)
        page.pack_start(label(tr("CRÉDITOS"), "eyebrow"),False,False,0)
        page.pack_start(label(tr("Genisson Emilio lidera o desenvolvimento e a manutenção deste port para Windows, Linux e Android. Seu trabalho inclui a integração do runtime, melhorias de renderização e desempenho, controles, launcher, validação e distribuição."), "muted", wrap=True), False, False, 0)
        page.pack_start(label(tr("O port se apoia no trabalho de HenryKun55 e colaboradores no Celosia (GPL-3.0) e de ran-j e colaboradores no PS2Recomp. Tenkaichi3Decomp é uma referência para o PS2. ForbiddenMemoriesPC e CrashBandicootPC são referências para o launcher. Shadow of the Colossus pertence a seus respectivos titulares."), "muted", wrap=True), False, False, 0)
        repository = self.repository_button("secondary")
        repository.set_halign(Gtk.Align.START)
        page.pack_start(repository, False, False, 0)
        install=style(Gtk.Button(label=tr("＋  Adicionar ao menu de aplicativos")),"secondary")
        install.set_halign(Gtk.Align.START); install.connect("clicked",self.install_menu)
        page.pack_start(install,False,False,0)
        self.install_status=label(tr("Abra o launcher pelo menu de aplicativos depois de criar o atalho."),"muted",wrap=True)
        page.pack_start(self.install_status,False,False,0)
        page.pack_start(Gtk.Box(),True,True,0)
        return page

    def navigate(self,name):
        changed = name != self.stack.get_visible_child_name()
        if name == "graphics":
            self.refresh_graphics()
        self.stack.set_visible_child_name(name)
        self.refresh_achievements()
        at_home = name == "home"
        self.masthead.set_reveal_child(at_home)
        if changed:
            for scroll in (self.page_scroller, self.navigation_rail.get_ancestor(Gtk.ScrolledWindow)):
                adjustment = scroll.get_vadjustment()
                adjustment.set_value(adjustment.get_lower())
        for key, button in self.nav.items():
            button.set_visible(key in ("achievements", "settings", "about"))
            context = button.get_style_context()
            (context.add_class if key == name else context.remove_class)("active")

    def refresh_achievements(self, *_):
        if (self.stack.get_visible_child_name() == "achievements"
                or self.menu_page is not None and self.menu_page[0] == "achievements"):
            self.achievements.refresh()
        return False

    def choose(self,*_):
        dialog=Gtk.FileChooserDialog(title=tr("Escolha sua ROM de Shadow of the Colossus"),parent=self.window,
                                     action=Gtk.FileChooserAction.OPEN)
        dialog.add_buttons(tr("Cancelar"),Gtk.ResponseType.CANCEL,tr("Selecionar ROM"),Gtk.ResponseType.OK)
        dialog.set_default_response(Gtk.ResponseType.OK)
        selected=Gtk.FileFilter(); selected.set_name("Shadow of the Colossus · ISO / RAR / ZIP / 7Z")
        for extension in ("iso","rar","zip","7z"):
            selected.add_pattern("*."+extension); selected.add_pattern("*."+extension.upper())
        dialog.add_filter(selected)
        self.configure_file_chooser(dialog)
        if dialog.run()==Gtk.ResponseType.OK:
            path=dialog.get_filename(); dialog.destroy(); self.prepare(path)
        else:
            dialog.destroy()

    def refresh_campaign_languages(self):
        boot = self.library.disc
        options = self.library.campaign_language_options()
        choice = self.campaign_language_choice
        saved = self.library.campaign_language_choice(options, self.preferences)
        draft = choice.get_active_id()
        syncing = self.syncing_settings
        keep_draft = (not syncing and self.menu_page is not None and self.menu_page[0] == "settings"
                      and self.settings_disc == boot and draft in options
                      and draft != self.saved_settings["campaign_language"])
        self.syncing_settings = True
        try:
            choice.remove_all()
            for key, name in options.items():
                choice.append(key, name)
            if saved:
                choice.set_active_id(draft if keep_draft else saved)
            else:
                choice.append("no-disc", tr("Importe sua ROM"))
                choice.set_active(0)
        finally:
            self.syncing_settings = syncing
        choice.set_sensitive(bool(options))
        self.settings_disc = boot
        if not syncing:
            self.saved_settings["campaign_language"] = saved
            self.settings_changed()

    def dropped(self,widget,context,x,y,selection,info,time):
        uris=selection.get_uris()
        accepted=False
        if not self.busy and not self.process and len(uris)==1:
            try:
                path,host=GLib.filename_from_uri(uris[0])
                if host and host!="localhost": raise ValueError(tr("Escolha um arquivo deste computador."))
                self.prepare(path); accepted=True
            except (GLib.Error,ValueError) as exc:
                self.error(tr("Confira o arquivo escolhido"),str(exc))
        Gtk.drag_finish(context,accepted,False,time)

    def update_status(self,text,error=False):
        self.status.set_text(text)
        self.status.set_tooltip_text(text)
        context=self.status.get_style_context()
        context.remove_class("ready"); context.remove_class("error")
        if error: context.add_class("error")
        return False

    def set_ready(self):
        self.file_title.set_text(self.library.state.get("name","Shadow of the Colossus"))
        self.file_title.set_tooltip_text(self.file_title.get_text())
        subtitle = ("SCES-53326  ·  Edição europeia PAL" if self.library.is_pal
                    else "SCUS-97472  ·  Edição americana validada")
        self.file_subtitle.set_text(tr(subtitle))
        self.file_subtitle.set_tooltip_text(self.file_subtitle.get_text())
        self.update_save_hint()
        self.update_status(tr("●  Pronto para jogar"))
        self.status.get_style_context().add_class("ready")
        self.play_button.set_sensitive(True)
        self.choose_button.set_label(tr("Trocar ROM…"))
        self.refresh_graphics()
        self.refresh_campaign_languages()
        self.refresh_prepare_controls()

    def refresh_prepare_controls(self):
        idle = not (self.busy or self.process or self.controller_process)
        self.compile_button.set_sensitive(bool(self.library.disc) and idle)
        self.stick_deadzone_panel.set_sensitive(idle)
        self.texture_panel.set_sensitive(idle and not self.library.is_pal)
        self.refresh_texture_pack()
        self.campaign_language_choice.set_sensitive(idle and bool(self.library.disc))
        self.scan_mode.set_sensitive(idle)
        assists_available = idle and bool(self.library.disc) and not self.library.is_pal
        self.health_choice.set_sensitive(assists_available)
        self.grip_choice.set_sensitive(assists_available)
        self.more_options.refresh()

    def compile_game(self, *_):
        if self.library.disc:
            self.set_more_options_open(False)
            return self.prepare()
        return False

    def pulse(self):
        if not self.busy or self.progress_determinate:
            return False
        self.progress.pulse()
        return True

    def update_prepare_progress(self, event):
        if not isinstance(event, PreparationProgress):
            self.prepare_detail.hide()
            return self.update_status(event)
        self.progress_determinate = True
        self.progress.set_fraction(event.fraction)
        self.prepare_detail.set_text(event.detail)
        self.prepare_detail.show()
        self.update_status(event.title)
        self.status.set_tooltip_text(str(event))
        return False

    def prepare(self, path=None):
        if self.busy or self.process or self.controller_process: return False
        self.prepare_only = path is None
        self.busy=True; self.failed=False
        self.refresh_prepare_controls()
        self.choose_button.set_sensitive(False); self.play_button.set_sensitive(False)
        self.status.set_tooltip_text(None)
        self.progress_determinate = False
        self.progress.set_fraction(0)
        self.progress.show()
        self.update_status(tr("Compilando em segundo plano…") if self.prepare_only else tr("Preparando seu jogo…"))
        GLib.timeout_add(80,self.pulse)
        def worker():
            error=None
            try:
                progress = lambda event: GLib.idle_add(self.update_prepare_progress, event)
                if self.prepare_only:
                    self.library.prepare_game(progress)
                else:
                    self.library.prepare(path,progress)
            except Exception as exc:
                error=exc
            GLib.idle_add(self.prepared, error)
        threading.Thread(target=worker,daemon=False).start()
        return False

    def prepared(self, error):
        self.busy=False; self.progress.hide(); self.choose_button.set_sensitive(True)
        self.prepare_detail.hide()
        self.refresh_prepare_controls()
        if self.closing: Gtk.main_quit(); return False
        if error:
            self.failed=True
            if self.prepare_only:
                self.update_status(tr("A compilação falhou. Tente novamente. Detalhes em last-prepare.log."), True)
                self.status.set_tooltip_text(str(error))
            elif isinstance(error, CompilationError):
                title = tr("Falha na compilação")
                self.update_status(title, True)
                self.error(title, str(error))
            else:
                self.update_status(tr("Não foi possível preparar essa ROM."),True)
                self.error(tr("Confira o arquivo escolhido"),str(error))
            self.play_button.set_sensitive(bool(self.library.disc))
        else:
            self.set_ready()
            if self.prepare_only:
                self.update_status(tr("Compilação pronta. Inicie o jogo quando quiser."))
                self.status.get_style_context().add_class("ready")
            elif self.args.test_game: GLib.idle_add(self.play)
            elif self.args.screenshot: GLib.timeout_add(500,self.capture_and_exit)
        return False

    def play(self,*_):
        if self.busy or self.process or self.controller_process: return False
        self.gamepad.suspend()
        self.busy=True; self.play_button.set_sensitive(False); self.choose_button.set_sensitive(False)
        self.refresh_prepare_controls()
        self.update_status(tr("Abrindo o jogo…"))
        self.progress_determinate = False
        self.progress.set_fraction(0)
        self.progress.show(); GLib.timeout_add(80,self.pulse)
        self.display_panel.set_sensitive(False); self.video_panel.set_sensitive(False)
        def worker():
            try:
                process=self.library.launch(self.args.test_game,lambda event: GLib.idle_add(self.update_prepare_progress, event))
                GLib.idle_add(self.game_started,process,None)
            except Exception as exc:
                GLib.idle_add(self.game_started,None,str(exc))
        threading.Thread(target=worker,daemon=False).start()
        return False

    def game_started(self,process,error):
        self.busy=False; self.progress.hide()
        self.prepare_detail.hide()
        if self.closing and (not self.library.appimage or process is None):
            Gtk.main_quit(); return False
        if error:
            self.failed=True; self.choose_button.set_sensitive(True); self.play_button.set_sensitive(True)
            self.display_panel.set_sensitive(True); self.video_panel.set_sensitive(True)
            self.update_status(tr("Não foi possível abrir o jogo."),True); self.error(tr("O jogo não abriu"),error)
        else:
            self.process = process
            self.play_caption.set_text(tr("Em jogo…"))
            self.play_button.get_accessible().set_name(tr("Em jogo…"))
            self.game_graphics = GameGraphics()
            self.feedback.close()
            self.update_status(tr("●  Jogo em execução"))
            GLib.timeout_add(300,self.watch_game)
        self.refresh_prepare_controls()
        return False

    def watch_game(self):
        code=self.process.poll()
        if self.game_graphics.active is None:
            self.game_graphics = self.graphics.last_game_api()
            if self.game_graphics.fallback:
                self.update_status(tr(VULKAN_FALLBACK))
        if code is None: return True
        if self.closing:
            Gtk.main_quit()
            return False
        self.process=None; self.choose_button.set_sensitive(True)
        self.display_panel.set_sensitive(True); self.video_panel.set_sensitive(True)
        self.play_caption.set_text(tr("Iniciar jogo"))
        self.play_button.get_accessible().set_name(tr("Iniciar jogo"))
        self.set_ready()
        self.refresh_achievements()
        if code:
            self.failed=True
            self.update_status(tr("O jogo encerrou com um erro."),True)
            self.error(tr("O jogo foi encerrado"), tr("Código de saída {code}.\n\nDetalhes em {path}").format(code=code, path=self.library.directory / "last-game.log"))
        elif self.args.test_game:
            directory = self.library.directory / "game-test"
            captures = sorted(directory.glob("frame_*.png"))
            log = (self.library.directory / "last-game.log").read_text(errors="replace")
            vulkan = self.game_graphics.active == "vulkan"
            vulkan_presented = "[graphics] Vulkan first frame presented" in log
            result = {"scope": "boot and presentation", "pal": self.library.is_pal,
                      "graphics_api_requested": self.game_graphics.requested,
                      "graphics_api_active": self.game_graphics.active,
                      "graphics_api_fallback": self.game_graphics.fallback,
                      "vulkan_presented": vulkan_presented,
                      "native_opengl": "[native] OpenGL renderer up" in log,
                      "gamecore": "GAMECORE entered" in log, "captures": len(captures)}
            reached_frame = "[exit] game frame " in log
            if self.library.is_pal:
                requested_native = "[launcher] pal_renderer=native" in log
                result["pal_renderer"] = "native" if requested_native else "gs"
                result["pal_native_presented"] = "[sotc:pal-native] presenting native PAL" in log
                renderer_ready = result["pal_native_presented"] == requested_native
            else:
                renderer_ready = (vulkan or result["native_opengl"]) and result["gamecore"]
            if self.game_graphics.requested == "vulkan":
                renderer_ready = renderer_ready and vulkan
            presentation_ok = vulkan_presented if vulkan else bool(captures)
            result["passed"] = reached_frame and renderer_ready and presentation_ok
            (directory / "report.json").write_text(json.dumps(result,indent=2)+"\n")
            self.failed |= not result["passed"]
            GLib.timeout_add(500,self.capture_and_exit)
        elif self.game_graphics.fallback:
            self.update_status(tr(VULKAN_FALLBACK))
        return False

    def error(self,title,text):
        if self.args.test_game or self.args.screenshot:
            print(title+": "+text,file=sys.stderr)
            if self.args.rom or self.args.test_game:
                GLib.timeout_add(100,self.capture_and_exit)
            return
        self.feedback.play("error")
        dialog=Gtk.MessageDialog(transient_for=self.window,flags=0,message_type=Gtk.MessageType.ERROR,
                                 buttons=Gtk.ButtonsType.NONE,text=title)
        dialog.add_button(tr("Fechar"), Gtk.ResponseType.CLOSE)
        dialog.set_default_response(Gtk.ResponseType.CLOSE)
        self.connect_dialog_feedback(dialog)
        dialog.format_secondary_text(text); dialog.run(); dialog.destroy()

    def build_saves_panel(self, parent, *, margin=24):
        from saves import SaveCards
        cards = SaveCards(self.library)
        panel = box(spacing=16, margin=margin)
        panel.pack_start(label(tr("Leve sua aventura para outro PC"), "section-title"), False, False, 0)
        panel.pack_start(label(tr("Importe seu cartão ou exporte uma cópia para usar em outro computador.\n"
                               "Depois, escolha Carregar jogo no menu do próprio jogo."), "muted", wrap=True), False, False, 0)
        location = label(str(cards.directory), "muted", wrap=True)
        location.set_selectable(True)
        panel.pack_start(location, False, False, 0)
        if SAVE_STATES_AVAILABLE and not self.library.is_pal:
            panel.pack_start(label(tr("Estados rápidos: F5 salva e F8 carrega durante o jogo.\n"
                                   "No menu F1 → Estados, escolha o slot rápido ou um dos cinco slots manuais.\n"
                                   "Os estados salvos continuam compatíveis após atualizações do aplicativo para a mesma edição do jogo. Continue salvando também nos altares."), "muted", wrap=True), False, False, 0)
            states_folder = Gtk.Button(label=tr("Abrir pasta dos estados ↗"))
            def open_states_folder(*_):
                try:
                    destination = self.library.player_directory / "savestates"
                    destination.mkdir(parents=True, exist_ok=True)
                    self.open_desktop_path(destination)
                except OSError as exc:
                    self.error(tr("Não foi possível abrir a pasta"), str(exc))
            states_folder.connect("clicked", open_states_folder)
            panel.pack_start(states_folder, False, False, 0)
        status = label(tr("Cartão 1 disponível.") if cards.card.is_file() else tr("Nenhum cartão salvo neste computador."), wrap=True)
        panel.pack_start(status, False, False, 0)
        row = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        folder = Gtk.Button(label=tr("Abrir pasta ↗"))
        def open_folder(*_):
            try:
                cards.directory.mkdir(parents=True, exist_ok=True)
                self.open_desktop_path(cards.directory)
            except OSError as exc:
                self.error(tr("Não foi possível abrir a pasta"), str(exc))
        folder.connect("clicked", open_folder)
        row.pack_start(folder, False, False, 0)
        for importing, caption in ((True, tr("Importar cartão…")), (False, tr("Exportar cartão…"))):
            button = Gtk.Button(label=caption)
            button.set_sensitive(not self.busy and self.process is None)
            def transfer(_, importing=importing):
                if self.busy or self.process is not None:
                    status.set_text(tr("Feche o jogo antes de importar ou exportar o cartão."))
                    return
                chooser = Gtk.FileChooserDialog(title=tr("Importar cartão PS2") if importing else tr("Exportar cartão PS2"),
                    transient_for=parent, action=Gtk.FileChooserAction.OPEN if importing else Gtk.FileChooserAction.SAVE)
                chooser.add_buttons(tr("Cancelar"), Gtk.ResponseType.CANCEL, tr("Importar") if importing else tr("Exportar"), Gtk.ResponseType.OK)
                chooser.set_default_response(Gtk.ResponseType.OK)
                if importing:
                    pattern = Gtk.FileFilter(); pattern.set_name(tr("Cartão PS2 (.ps2)"))
                    pattern.add_pattern("*.ps2"); pattern.add_pattern("*.PS2"); chooser.add_filter(pattern)
                else:
                    chooser.set_current_name("Mcd001.ps2"); chooser.set_do_overwrite_confirmation(True)
                self.configure_file_chooser(chooser)
                response = chooser.run(); selected = chooser.get_filename(); chooser.destroy()
                if response != Gtk.ResponseType.OK or not selected:
                    return
                try:
                    if importing:
                        backup = cards.import_card(selected)
                        status.set_text(tr("Cartão importado. Abra o jogo e escolha Carregar jogo.") +
                                        ("\n" + tr("Cartão anterior preservado em {path}").format(path=backup) if backup else ""))
                    else:
                        cards.export_card(selected)
                        status.set_text(tr("Cópia exportada. No outro PC, use Meus saves → Importar cartão."))
                except (OSError, ValueError) as exc:
                    self.error(tr("Não foi possível transferir o cartão"), str(exc))
            button.connect("clicked", transfer)
            row.pack_start(button, False, False, 0)
        panel.pack_start(row, False, False, 0)
        if self.busy or self.process is not None:
            panel.pack_start(label(tr("Feche o jogo para importar ou exportar com segurança."), "muted", wrap=True), False, False, 0)
        return panel

    def open_saves(self, *_):
        dialog = Gtk.Dialog(title=tr("Meus saves"), transient_for=self.window, modal=True)
        dialog.set_default_size(620, 260)
        dialog.add_button(tr("Fechar"), Gtk.ResponseType.CLOSE)
        dialog.set_default_response(Gtk.ResponseType.CLOSE)
        dialog.get_content_area().pack_start(self.build_saves_panel(dialog), True, True, 0)
        self.connect_dialog_feedback(dialog)
        dialog.show_all(); dialog.run(); dialog.destroy()

    def open_desktop_path(self, path):
        # Running xdg-open/GIO with the frozen GTK libraries can break host
        # file managers on other distributions. Keep this off the GTK thread.
        from desktop_services import open_path
        def worker():
            try:
                open_path(path)
            except OSError as exc:
                GLib.idle_add(self.error, tr("Não foi possível abrir o aplicativo padrão"), str(exc))
        threading.Thread(target=worker, daemon=True).start()

    def install_menu(self,*_):
        try:
            self.library.install_desktop_entry()
            self.install_status.set_text(tr("✓  Atalho criado! Procure “Shadow of the Colossus PC” no menu de aplicativos."))
        except OSError as exc:
            self.error(tr("Não foi possível criar o atalho"),str(exc))

    def capture_and_exit(self):
        if self.args.screenshot:
            # Draw the actual widget tree. GDK's X11 window readback can abort
            # inside Cairo 1.16 under Xvfb; widget rendering works on Wayland too.
            surface=cairo.ImageSurface(cairo.FORMAT_ARGB32,self.window.get_allocated_width(),self.window.get_allocated_height())
            self.window.draw(cairo.Context(surface))
            output=Path(self.args.screenshot); output.parent.mkdir(parents=True,exist_ok=True)
            surface.write_to_png(str(output))
        if self.args.test_game:
            result={"passed":not self.failed,"disc":str(self.library.disc),
                    "frame_created":(self.library.directory / "game-test" / "report.json").is_file()}
            (self.library.directory / "launcher-test.json").write_text(json.dumps(result,indent=2)+"\n")
        Gtk.main_quit(); return False

    def close(self,*_):
        if not self.can_leave_settings():
            return True
        if self.busy or (self.library.appimage and self.process):
            self.closing=True; self.window.hide(); return True
        Gtk.main_quit(); return False


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom",type=Path,help=argparse.SUPPRESS)
    parser.add_argument("--data-dir",type=Path,default=os.environ.get("SOTC_DATA_DIR"),help=argparse.SUPPRESS)
    parser.add_argument("--screenshot",type=Path,help=argparse.SUPPRESS)
    parser.add_argument("--test-game",action="store_true",help=argparse.SUPPRESS)
    parser.add_argument("--install-shortcut",action="store_true",help=argparse.SUPPRESS)
    parser.add_argument("--no-update-check",action="store_true",help=argparse.SUPPRESS)
    parser.add_argument("--page", choices=tuple(key for key, *_ in PAGES) + ("more",), default="home", help=argparse.SUPPRESS)
    parser.add_argument("--recomplauncher-controls", action="store_true",
                        help="open Controls using the profile shared with RecompLauncher")
    args=parser.parse_args()
    if args.recomplauncher_controls:
        args.page = "controls"
        args.no_update_check = True
        if args.data_dir is None:
            args.data_dir = data_directory()
    if args.install_shortcut:
        print(Library(args.data_dir).install_desktop_entry()); return 0
    library = globals().pop("BOOTSTRAP_LIBRARY", None)
    while True:
        if library is None:
            library = Library.for_launch(args.data_dir)
        if args.test_game and not args.rom and not library.disc:
            parser.error("--test-game requires an imported disc or --rom")
        launcher=Launcher(args, library)
        confirm_startup(launcher.library.program)
        try:
            Gtk.main()
        finally:
            launcher.disposed = True
            GLib.source_remove(launcher.gamepad_timer)
            if launcher.update_timer is not None:
                GLib.source_remove(launcher.update_timer)
            launcher.gamepad.suspend()
            launcher.window.destroy()
        if not launcher.restart_settings:
            return int(launcher.failed)
        library = None
        args.page = "settings"


if __name__=="__main__":
    raise SystemExit(main())
