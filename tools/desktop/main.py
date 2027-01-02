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

from model import Library, SAVE_STATES_AVAILABLE, VERSION, assets_directory, atomic_json, data_directory
from graphics import (DESKTOP_PRESETS, FRAME_GENERATION, GAME_SETTINGS, GRAPHICS_PROFILES, LEGACY_PROFILES, MENU_LANGUAGES, VULKAN_FALLBACK,
                      WINDOW_RESOLUTIONS, GameGraphics, Graphics)
from gamepad import Gamepad
from language import (DEFAULT_STICK_DEADZONE, GRAPHICS_APIS, LANGUAGES, MAX_STICK_DEADZONE,
                      PAL_RENDERERS, PREFERENCES, SCAN_MODES, STICK_DEADZONES,
                      activate, preferences, translate as tr)
from launcher_audio import LauncherAudio
from pipeline import CompilationError, PreparationProgress
from texture_mods import TextureMods
from texture_pack_import import MissingTextureDumps, report_text
from updates import (REPOSITORY, RateLimitedError, check_for_update, confirm_startup,
                     fetch_release_notes, installed_release, release_highlights,
                     restart_with_update, stage_update)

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
    for font_file in sorted((assets_directory() / "fonts").glob("*.?tf")):
        register_font(str(font_file), 0x10, None)

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
gi.require_foreign("cairo")
from gi.repository import Gdk, GdkPixbuf, GLib, GObject, Gtk, Pango
import cairo

from achievements_page import AchievementsPage
import controller_focus
from motion import FocusButton
from more_options import MoreOptions
from widgets import Artwork, Clamp, Fit, Hints, Icon, Medal, Scroll, box, label, style

WIDESCREEN_MODE = 3  # matches the persisted hostmenu::ScreenMode


# The tabs of the title bar, then the categories inside Settings.
TABS = (("home", "Jogo"), ("achievements", "Conquistas"), ("saves", "Saves"),
        ("settings", "Configurações"), ("about", "Sobre"))
SETTINGS_PAGES = (("settings", "Geral", "settings"), ("graphics", "Gráficos", "screen"),
                  ("textures", "Texturas", "texture"), ("controls", "Controles", "gamepad"),
                  ("maintenance", "Manutenção", "maintenance"))
SETTINGS_NAMES = tuple(name for name, *_ in SETTINGS_PAGES)
# The order in which the shoulder buttons and Page Up/Down go through the pages.
PAGES = ("home", "achievements", "saves", *SETTINGS_NAMES, "about")
KEYBOARD_HINT = "Setas mover · Enter confirmar · Esc voltar · F1 configurações · F11 tela cheia"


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
        self.busy = self.preparing = self.opening = False; self.process = None; self.closing = False; self.failed = False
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
        self.page = "home"
        self.message = False
        self.discard_settings_dialog = None
        self.syncing_settings = False
        provider = Gtk.CssProvider(); provider.load_from_path(str(assets_directory() / "style.css"))
        Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        settings = Gtk.Settings.get_default()
        # The style builds on the dark theme inside GTK, not on the one of the system.
        settings.set_property("gtk-theme-name", "Adwaita")
        settings.set_property("gtk-application-prefer-dark-theme", True)
        self.window = Gtk.Window(title="Shadow of the Colossus PC")
        self.window.set_wmclass("shadow-of-the-colossus-pc", "ShadowOfTheColossusPC")
        self.window.set_default_size(1280, 730); self.window.set_size_request(900, 580)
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
        # An empty title keeps GTK from drawing the window name between the tabs.
        self.header.set_custom_title(Gtk.Box())
        self.tabs_bar, self.tools_bar = self.build_tabs(), self.build_tools()
        self.header.pack_start(self.tabs_bar)
        self.header.pack_end(self.tools_bar)
        self.window.set_titlebar(self.header)

        root = self.content_root = box(classes=("launcher-root",))
        # Full screen has no title bar, so the tabs move to this one.
        self.fullscreen_bar = box(Gtk.Orientation.HORIZONTAL, classes=("launcher-header",))
        self.fullscreen_bar.set_no_show_all(True)
        root.pack_start(self.fullscreen_bar, False, False, 0)
        self.shell = style(Gtk.EventBox(), "shell")
        self.shell.add(root)
        self.window.add(self.shell)

        self.achievements = AchievementsPage(self.library, self.preferences["language"])
        self.scrollers = {}
        self.settings_stack = self.page_stack()
        for name, page in (("settings", self.settings_page()), ("graphics", self.graphics_page()),
                           ("textures", self.textures_page()), ("controls", self.controls()),
                           ("maintenance", self.maintenance_page())):
            self.settings_stack.add_named(page, name)
        self.stack = self.page_stack()
        self.saves_holder = box()
        for name, page in (("home", self.home_page()),
                           ("achievements", self.scrolled("achievements", self.achievements, "wide-page")),
                           ("saves", self.scrolled("saves", self.saves_holder, "wide-page")),
                           ("settings", self.settings_frame()),
                           ("about", self.scrolled("about", self.about(), "wide-page"))):
            self.stack.add_named(page, name)
        root.pack_start(self.stack, True, True, 0)
        root.pack_end(self.build_footer(), False, False, 0)
        self.connect_feedback(self.shell)
        self.connect_feedback(self.header)
        self.window.connect("set-focus", self.focus_feedback)
        self.reset_settings_form()
        self.window.show_all()
        self.mark_page()
        self.refresh_achievements()
        self.set_presentation(self.presentation_fullscreen)
        self.progress.hide()
        if self.library.disc:
            self.set_ready()
        else:
            self.play_button.set_sensitive(False)
            self.refresh_prepare_controls()
        self.focus_gamepad_page()
        page = "maintenance" if args.page == "more" else args.page
        if page != "home":
            self.open_page(page)
        target = Gtk.TargetEntry.new("text/uri-list",0,0)
        self.shell.drag_dest_set(Gtk.DestDefaults.ALL,[target],Gdk.DragAction.COPY)
        self.shell.connect("drag-data-received", self.dropped)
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
            self.load_news()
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
        focus = controller_focus.focus_widget(self.window)
        combo_open = isinstance(focus, Gtk.ComboBox) and focus.get_property("popup-shown")
        if event.keyval == Gdk.KEY_F11:
            self.toggle_presentation()
            return True
        if event.keyval == Gdk.KEY_F1:
            self.toggle_settings()
            return True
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

    def open_page(self, name):
        """Show a page from the keyboard, a controller or the command line."""
        if name == self.page or not self.navigate(name):
            return
        self.feedback.play("confirm")
        self.window.set_focus_visible(True)
        if name == "home":
            self.focus_gamepad_page()
        else:
            controller_focus.grab(self.settings_nav[name] if name in SETTINGS_NAMES else self.nav[name])

    def toggle_settings(self):
        self.open_page("home" if self.page in SETTINGS_NAMES else "settings")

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
        title = tr("Sair da tela cheia") if enabled else tr("Tela cheia")
        self.presentation_icon.set_icon("window" if enabled else "fullscreen")
        self.presentation_button.set_tooltip_text(title + " · F11")
        self.presentation_button.get_accessible().set_name(title)
        self.exit_button.set_visible(enabled)
        focus = self.window.get_focus()
        for bar, pack in ((self.tabs_bar, "pack_start"), (self.tools_bar, "pack_end")):
            bar.get_parent().remove(bar)
            if enabled:
                getattr(self.fullscreen_bar, pack)(bar, False, False, 0)
            else:
                getattr(self.header, pack)(bar)
        self.header.set_visible(not enabled)
        self.fullscreen_bar.set_visible(enabled)
        if focus is not None:
            focus.grab_focus()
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
            return tr(KEYBOARD_HINT)
        xbox = resolved == "xbox"
        confirm, back, tabs, start = ("A", "B", "LB/RB", "Menu") if xbox else ("✕", "○", "L1/R1", "Options")
        return tr("Direcional/analógico mover · {confirm} confirmar · {back} voltar · {tabs} trocar aba · {start} jogar · Select configurações").format(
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
        hint = self.controller_hint_text() if self.gamepad.connected else tr(KEYBOARD_HINT)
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
        if is_main and action == "menu":
            self.toggle_settings()
            return
        if is_main and action in ("previous", "next"):
            step = 1 if action == "next" else -1
            self.open_page(PAGES[(PAGES.index(self.page) + step) % len(PAGES)])
        elif action == "back":
            if is_main:
                if self.page != "home":
                    if self.navigate("home"):
                        self.feedback.play("back")
                        self.focus_gamepad_page()
                elif self.presentation_fullscreen:
                    self.feedback.play("back")
                    self.toggle_presentation()
            elif isinstance(target, Gtk.Dialog):
                self.feedback.play("back")
                target.response(Gtk.ResponseType.CANCEL)
        elif action == "play":
            if is_main and self.play_button.is_sensitive() and self.navigate("home"):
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
            button = style(Gtk.Button(label=row[max(0, combo.get_entry_text_column())]), "secondary")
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
        if self.page == "home":
            preferred = self.play_button if self.play_button.is_sensitive() else self.choose_button
            if preferred.is_sensitive():
                controller_focus.grab(preferred)
                return
        preferred = next(controller_focus.focusables(self.stack.get_visible_child()), self.presentation_button)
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

    def icon_button(self, title, icon, callback, *appearance, size=19, spacing=12):
        """A button with an icon and, for a visible title, its caption."""
        button = style(FocusButton(), *appearance)
        row = box(Gtk.Orientation.HORIZONTAL, spacing)
        row.set_halign(Gtk.Align.CENTER if "play" in appearance else Gtk.Align.FILL)
        row.pack_start(Icon(icon, size), False, False, 0)
        if "tool" not in appearance:
            row.pack_start(label(tr(title)), True, True, 0)
        else:
            button.set_tooltip_text(tr(title))
        button.add(row)
        button.get_accessible().set_name(tr(title))
        button.connect("clicked", callback)
        return button

    def page_stack(self):
        stack = Gtk.Stack(transition_type=Gtk.StackTransitionType.CROSSFADE, transition_duration=160,
                          hhomogeneous=False, vhomogeneous=False)
        return stack

    def scrolled(self, name, content, *classes, maximum=1332):
        scroll = self.scrollers[name] = style(Scroll(110), "main-scroll")
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_shadow_type(Gtk.ShadowType.NONE)
        scroll.add(Clamp(content, maximum, *classes))
        return scroll

    def build_tabs(self):
        tabs = box(Gtk.Orientation.HORIZONTAL, classes=("tabs",))
        emblem = Artwork(small=True)
        emblem.set_margin_end(14)
        emblem.set_valign(Gtk.Align.CENTER)
        tabs.pack_start(emblem, False, False, 0)
        self.nav = {}
        for name, title in TABS:
            button = style(Gtk.Button(label=tr(title)), "tab")
            button.connect("clicked", lambda _, page=name: self.navigate(page))
            tabs.pack_start(button, False, False, 0)
            self.nav[name] = button
        return tabs

    def build_tools(self):
        tools = box(Gtk.Orientation.HORIZONTAL, 2, classes=("tools",))
        self.update_button = style(FocusButton(label=tr("Atualizar")), "update-button")
        self.update_button.set_image(Icon("download", 16))
        self.update_button.set_always_show_image(True)
        self.update_button.set_valign(Gtk.Align.CENTER)
        self.update_button.set_margin_end(6)
        self.update_button.set_no_show_all(True)
        self.update_button.connect("clicked", self.install_update)
        tools.pack_start(self.update_button, False, False, 0)

        self.check_button = style(FocusButton(), "version")
        version = box(Gtk.Orientation.HORIZONTAL, 7)
        self.version_icon = Icon("refresh", 16)
        version.pack_start(self.version_icon, False, False, 0)
        version.pack_start(label(f"v{VERSION}"), False, False, 0)
        self.check_button.add(version)
        self.check_button.set_valign(Gtk.Align.CENTER)
        self.check_button.set_tooltip_text(tr("Verificar agora"))
        self.check_button.get_accessible().set_name(tr("Verificar agora"))
        self.check_button.connect("clicked", self.check_updates)
        tools.pack_start(self.check_button, False, False, 0)
        tools.pack_start(self.repository_button(), False, False, 0)
        self.presentation_button = self.icon_button("Tela cheia", "fullscreen", self.toggle_presentation, "tool", size=17)
        self.presentation_icon = self.presentation_button.get_child().get_children()[0]
        self.presentation_button.set_valign(Gtk.Align.CENTER)
        tools.pack_start(self.presentation_button, False, False, 0)
        self.exit_button = self.icon_button("Sair", "close", self.close, "tool", size=18)
        self.exit_button.set_valign(Gtk.Align.CENTER)
        self.exit_button.set_no_show_all(True)
        self.exit_button.get_child().show_all()
        tools.pack_start(self.exit_button, False, False, 0)
        return tools

    def fact(self, icon, title, value):
        row = box(Gtk.Orientation.HORIZONTAL, 12, classes=("fact",))
        row.pack_start(Icon(icon, 22), False, False, 0)
        text = box(spacing=1)
        text.set_valign(Gtk.Align.CENTER)
        text.pack_start(label(tr(title), "small", "muted"), False, False, 0)
        text.pack_start(value, False, False, 0)
        row.pack_start(text, False, False, 0)
        return row, text

    def home_page(self):
        page = box()
        hero = Gtk.Overlay()
        art = Artwork()
        art.set_size_request(-1, 190)
        hero.add(art)
        logo = box(classes=("logo",))
        logo.set_halign(Gtk.Align.START)
        logo.set_valign(Gtk.Align.END)
        logo.pack_start(label("SHADOW OF THE", "logo-prefix"), False, False, 0)
        logo.pack_start(label("COLOSSUS", "logo-title"), False, False, 0)
        hero.add_overlay(logo)
        page.pack_start(hero, True, True, 0)
        page.pack_start(self.play_bar(), False, False, 0)

        # With no disc yet, the steps take the place of the progress.
        self.home_details = self.page_stack()
        self.home_details.add_named(self.first_steps(), "steps")
        self.home_details.add_named(self.progress_and_news(), "progress")
        scroll = self.scrolled("home", self.home_details, "home-details", maximum=1600)
        page.pack_start(scroll, False, True, 0)
        return page

    def play_bar(self):
        bar = self.home_bar = box(Gtk.Orientation.HORIZONTAL, 28, classes=("play-bar",))
        self.disc_icon = style(Icon("disc", 40), "accent")
        bar.pack_start(self.disc_icon, False, False, 0)
        self.play_button = self.icon_button("Iniciar jogo", "play", self.play, "play", size=20)
        self.play_button.set_size_request(218, 58)
        self.play_button.set_valign(Gtk.Align.CENTER)
        self.play_icon, self.play_caption = self.play_button.get_child().get_children()
        bar.pack_start(self.play_button, False, False, 0)

        self.info = Gtk.Stack(hhomogeneous=False, vhomogeneous=True)
        self.info.set_valign(Gtk.Align.CENTER)
        intro = box(spacing=3)
        intro.set_valign(Gtk.Align.CENTER)
        intro.pack_start(label(tr("Escolha o seu disco para começar"), "bar-title", wrap=True), False, False, 0)
        intro.pack_start(label(tr("Arraste o arquivo para cá ou procure no computador. ISO, RAR, ZIP ou 7Z, edições USA e PAL."),
                               "muted", wrap=True), False, False, 0)
        self.info.add_named(intro, "intro")

        facts = Fit(spacing=34)
        self.file_title = label("", "fact-value")
        self.disc_fact, _ = self.fact("disc", "Disco pronto", self.file_title)
        self.api_value = label("", "fact-value")
        self.api_fact, _ = self.fact("screen", "API gráfica", self.api_value)
        self.api_fact.set_no_show_all(True)
        self.achievements_fact = label("", "fact-value")
        achievements, text = self.fact("trophy", "Conquistas", self.achievements_fact)
        self.achievements_bar = Gtk.ProgressBar()
        self.achievements_bar.set_size_request(138, -1)
        text.pack_start(self.achievements_bar, False, False, 3)
        self.profile_value = label("", "fact-value")
        self.profile_fact, _ = self.fact("sliders", "Perfil gráfico", self.profile_value)
        for fact in (self.disc_fact, self.api_fact, achievements, self.profile_fact):
            facts.pack_start(fact, False, False, 0)
        self.info.add_named(facts, "facts")

        activity = box(spacing=8)
        activity.set_valign(Gtk.Align.CENTER)
        state = box(Gtk.Orientation.HORIZONTAL, 16)
        self.status = label("", "status", wrap=True)
        self.status.set_max_width_chars(60)
        state.pack_start(self.status, True, True, 0)
        self.prepare_detail = label("", "small", "muted")
        self.prepare_detail.set_justify(Gtk.Justification.RIGHT)
        self.prepare_detail.set_no_show_all(True)
        state.pack_end(self.prepare_detail, False, False, 0)
        activity.pack_start(state, False, False, 0)
        self.progress = style(Gtk.ProgressBar(), "activity-progress")
        self.progress.set_no_show_all(True)
        activity.pack_start(self.progress, False, False, 0)
        self.info.add_named(activity, "activity")
        bar.pack_start(self.info, True, True, 0)

        actions = box(Gtk.Orientation.HORIZONTAL, 8)
        actions.set_valign(Gtk.Align.CENTER)
        self.choose_button = self.icon_button("Escolher arquivo…", "folder", self.choose, "secondary", size=17, spacing=9)
        self.choose_icon, self.choose_caption = self.choose_button.get_child().get_children()
        self.choose_button.set_tooltip_text(tr("Dica: você também pode arrastar o arquivo para a janela."))
        actions.pack_start(self.choose_button, False, False, 0)
        self.graphics_button = self.icon_button("Gráficos", "settings", lambda *_: self.navigate("graphics"),
                                                "secondary", "tool", size=19)
        actions.pack_start(self.graphics_button, False, False, 0)
        bar.pack_end(actions, False, False, 0)
        self.update_save_hint()
        return bar

    def flow(self, *children, columns, spacing=36, homogeneous=False):
        """Place blocks side by side, or one under the other in a narrow window."""
        flow = Gtk.FlowBox(homogeneous=homogeneous, selection_mode=Gtk.SelectionMode.NONE,
                           min_children_per_line=1, max_children_per_line=columns,
                           column_spacing=spacing, row_spacing=22)
        for block in children:
            child = Gtk.FlowBoxChild(can_focus=False)
            child.add(block)
            flow.add(child)
        return flow

    def first_steps(self):
        steps = []
        for number, title, text in (
            ("1", "Escolha o disco", "O launcher confere a edição. Seu arquivo fica apenas neste computador."),
            ("2", "Aguarde a preparação", "O jogo é compilado uma vez, no seu computador. Você acompanha o progresso aqui."),
            ("3", "Jogue", "Nas próximas vezes, é só clicar em Iniciar jogo."),
        ):
            step = box(Gtk.Orientation.HORIZONTAL, 14)
            figure = label(number, "step-number")
            figure.set_valign(Gtk.Align.START)
            figure.set_size_request(24, -1)
            step.pack_start(figure, False, False, 0)
            words = box(spacing=3)
            words.pack_start(label(tr(title), "bar-title"), False, False, 0)
            body = label(tr(text), "muted", wrap=True)
            body.set_width_chars(26)
            body.set_max_width_chars(42)
            words.pack_start(body, False, False, 0)
            step.pack_start(words, True, True, 0)
            steps.append(step)
        return self.flow(*steps, columns=3, homogeneous=True)

    def progress_and_news(self):
        colossi = box(spacing=14)
        heading = box(Gtk.Orientation.HORIZONTAL, 10)
        heading.pack_start(label(tr("Colossos derrotados"), "panel-title"), False, False, 0)
        self.medals_count = label("", "small", "muted")
        heading.pack_start(self.medals_count, False, False, 0)
        colossi.pack_start(heading, False, False, 0)
        row = box(Gtk.Orientation.HORIZONTAL, 24)
        grid = Gtk.Grid(row_spacing=12, column_spacing=14)
        self.medals = {}
        self.achievements.refresh()
        for achievement in self.achievements.catalog:
            name, _description = achievement.text(self.preferences["language"])
            numbered = achievement.id.startswith("colossus_")
            try:
                medal = Medal(self.achievements.directory / achievement.icon, 66 if numbered else 82)
            except GLib.Error:
                continue
            medal.set_tooltip_text(name)
            self.medals[achievement.id] = medal
            if numbered:
                position = sum(key.startswith("colossus_") for key in self.medals) - 1
                grid.attach(medal, position % 8, position // 8, 1, 1)
            elif achievement.id == "campaign_complete":
                ending = box(spacing=8)
                ending.set_valign(Gtk.Align.CENTER)
                ending.pack_start(medal, False, False, 0)
                caption = label(name, "small", "muted", wrap=True)
                caption.set_max_width_chars(12)
                caption.set_justify(Gtk.Justification.CENTER)
                caption.set_xalign(.5)
                ending.pack_start(caption, False, False, 0)
        row.pack_start(grid, False, False, 0)
        if "campaign_complete" in self.medals:
            row.pack_start(Gtk.Separator(orientation=Gtk.Orientation.VERTICAL), False, False, 0)
            row.pack_start(ending, False, False, 0)
        colossi.pack_start(row, False, False, 0)

        news = box(spacing=12)
        news.set_size_request(340, -1)
        news.pack_start(label(tr("Novidades da {version}").format(version=VERSION), "panel-title"), False, False, 0)
        self.news_items = box(spacing=10)
        news.pack_start(self.news_items, False, False, 0)
        self.update_status_label = label(tr("Versão instalada {version}").format(version=VERSION), "muted", wrap=True)
        self.update_status_label.set_max_width_chars(44)
        news.pack_start(self.update_status_label, False, False, 0)
        self.update_progress = Gtk.ProgressBar()
        self.update_progress.set_no_show_all(True)
        news.pack_start(self.update_progress, False, False, 0)
        self.notes_button = style(FocusButton(), "link")
        notes = box(Gtk.Orientation.HORIZONTAL, 6)
        notes.pack_start(label(tr("Notas da versão")), False, False, 0)
        notes.pack_start(Icon("arrow", 15), False, False, 0)
        self.notes_button.add(notes)
        self.notes_button.set_halign(Gtk.Align.START)
        self.notes_button.connect("clicked", self.show_release_notes)
        news.pack_start(self.notes_button, False, False, 0)
        return self.flow(colossi, news, columns=2)

    def load_news(self):
        """Fetch the notes of the running version once, then keep a copy."""
        path = self.library.directory / f"release-notes-{VERSION}.md"

        def worker():
            try:
                notes = path.read_text(encoding="utf-8")
            except OSError:
                try:
                    notes = fetch_release_notes(installed_release(VERSION))
                    if notes:
                        path.write_text(notes, encoding="utf-8")
                except Exception:
                    # The news are optional. The update check reports connection problems.
                    return
            GLib.idle_add(self.show_news, notes)

        threading.Thread(target=worker, daemon=True).start()

    def show_news(self, notes):
        if self.disposed:
            return False
        for child in self.news_items.get_children():
            child.destroy()
        for title, summary in release_highlights(notes, self.preferences["language"], 2):
            row = box(Gtk.Orientation.HORIZONTAL, 12)
            icon = style(Icon("star", 18), "accent")
            icon.set_valign(Gtk.Align.START)
            row.pack_start(icon, False, False, 0)
            text = box(spacing=1)
            for words, name, lines in ((title, "news-title", 1), (summary, "muted", 2)):
                line = label(words, name, wrap=True)
                line.set_width_chars(30)
                line.set_max_width_chars(42)
                line.set_lines(lines)
                line.set_ellipsize(Pango.EllipsizeMode.END)
                text.pack_start(line, False, False, 0)
            row.pack_start(text, True, True, 0)
            self.news_items.pack_start(row, False, False, 0)
        self.news_items.show_all()
        return False

    def refresh_home(self):
        """Match the play bar to the disc, the preparation and the game."""
        disc = self.library.disc is not None
        working = self.preparing or self.opening
        running = self.process is not None
        first = not (disc or working)
        self.disc_icon.set_visible(first)
        self.play_button.set_visible(not first)
        self.graphics_button.set_visible(not first)
        context = self.home_bar.get_style_context()
        (context.add_class if first else context.remove_class)("first-run")
        if running:
            caption, icon = tr("Em jogo…"), "gamepad"
        elif working:
            caption, icon = tr("Abrindo…") if self.opening else tr("Preparando…"), "refresh"
        else:
            caption, icon = tr("Iniciar jogo"), "play"
        self.play_caption.set_text(caption)
        self.play_icon.set_icon(icon)
        self.play_button.get_accessible().set_name(caption)
        self.choose_button.set_visible(not running)
        self.choose_caption.set_text(tr("Trocar disco") if disc else tr("Escolher arquivo…"))
        self.choose_icon.set_icon("disc" if disc else "folder")
        context = self.choose_button.get_style_context()
        (context.add_class if first else context.remove_class)("primary")
        self.file_title.set_text(tr("Edição PAL") if self.library.is_pal else tr("Edição USA"))
        serial = "SCES-53326" if self.library.is_pal else "SCUS-97472"
        self.disc_fact.set_tooltip_text(f"{self.library.state.get('name', '')}\n{serial}".strip() if disc else None)
        self.profile_value.set_text(self.profile_name())
        api = self.game_graphics.active if running else None
        self.api_fact.set_visible(bool(api))
        self.api_value.set_text({"opengl": "OpenGL", "vulkan": "Vulkan"}.get(api, ""))
        self.profile_fact.set_visible(not api)
        self.info.set_visible_child_name("activity" if working or self.message else "intro" if first else "facts")
        self.home_details.set_visible_child_name("progress" if disc else "steps")

    def repository_button(self, caption=False):
        button = style(FocusButton(), "secondary" if caption else "tool")
        row = box(Gtk.Orientation.HORIZONTAL, 10)
        pixbuf = GdkPixbuf.Pixbuf.new_from_file_at_scale(
            str(assets_directory() / "github-colossus.png"), 26, 26, True)
        row.pack_start(Gtk.Image.new_from_pixbuf(pixbuf), False, False, 0)
        if caption:
            row.pack_start(label("GitHub"), True, True, 0)
        button.add(row)
        button.set_valign(Gtk.Align.CENTER)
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

    def build_footer(self):
        footer = box(Gtk.Orientation.HORIZONTAL, classes=("footer",))
        self.gamepad_hint = Hints()
        self.gamepad_hint.set_text(self.controller_hint_text())
        footer.pack_start(self.gamepad_hint, True, True, 0)
        return footer

    def settings_frame(self):
        frame = box(Gtk.Orientation.HORIZONTAL)
        side = box(spacing=4, classes=("settings-side",))
        self.settings_nav = {}
        for name, title, icon in SETTINGS_PAGES:
            button = self.icon_button(title, icon, lambda _, page=name: self.navigate(page), "side-item")
            side.pack_start(button, False, False, 0)
            self.settings_nav[name] = button
        frame.pack_start(side, False, False, 0)
        frame.pack_start(self.settings_stack, True, True, 0)
        return frame

    def settings_section(self, name, title, content, *extra, action=None):
        """A settings category: a heading that stays put over scrolling options."""
        section = box()
        heading = box(spacing=12, classes=("settings-heading",))
        row = box(Gtk.Orientation.HORIZONTAL, 24)
        row.pack_start(label(tr(title), "section-title"), action is None, True, 0)
        if action is not None:
            row.pack_start(action, True, True, 0)
        heading.pack_start(row, False, False, 0)
        for widget in extra:
            heading.pack_start(widget, False, False, 0)
        section.pack_start(Clamp(heading, 1152), False, False, 0)
        section.pack_start(self.scrolled(name, content, "settings-page", maximum=1152), True, True, 0)
        return section

    def setting_row(self, title, control, description="", *, width=290):
        """One option: its name and explanation at left, the control at right."""
        row = box(Gtk.Orientation.HORIZONTAL, 24, classes=("setting-row",))
        text = box(spacing=2)
        text.set_valign(Gtk.Align.CENTER)
        text.pack_start(label(tr(title), "setting-title", wrap=True), False, False, 0)
        if description:
            text.pack_start(label(tr(description), "small", "muted", wrap=True), False, False, 0)
        row.pack_start(text, True, True, 0)
        control.set_valign(Gtk.Align.CENTER)
        if width and not isinstance(control, Gtk.CheckButton):
            control.set_size_request(width, -1)
        control.get_accessible().set_name(tr(title))
        row.pack_end(control, False, False, 0)
        return row

    def toggle(self):
        return style(Gtk.CheckButton(), "toggle")

    def slider(self, lower, upper, step, text):
        """A slider that keeps to its steps and writes its value beside it."""
        scale = style(Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, lower, upper, step), "slider")
        scale.set_value_pos(Gtk.PositionType.RIGHT)
        scale.connect("format-value", lambda _, value: text(value))
        # The wheel scrolls the page. It must not change an option on the way.
        scale.connect("scroll-event", lambda widget, _: GObject.signal_stop_emission_by_name(widget, "scroll-event"))
        return scale

    def number(self, value):
        text = f"{value:g}"
        return text.replace(".", ",") if self.preferences["language"] in ("pt", "es") else text

    def update_save_hint(self):
        if SAVE_STATES_AVAILABLE:
            message = ("Na edição PAL, salve no cartão de memória." if self.library.is_pal
                       else "Durante o jogo: F5 salva rápido · F8 carrega · F1 gerencia estados.")
            self.play_button.set_tooltip_text(tr(message))

    def controls(self):
        page=box(spacing=18)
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
        self.controller_status.set_no_show_all(True)
        self.controller_status.connect("notify::label", lambda status, _: status.set_visible(bool(status.get_text())))
        page.pack_start(self.controller_status, False, False, 0)
        self.stick_deadzone_panel = box(spacing=8, classes=("panel",))
        self.stick_deadzone_panel.pack_start(label(tr("Zona morta dos analógicos"), "panel-title"), False, False, 0)
        self.stick_deadzones = {}
        self.syncing_stick_deadzones = False
        for key, title in (("left_stick_deadzone", "Analógico esquerdo (%)"),
                           ("right_stick_deadzone", "Analógico direito (%)")):
            spin = Gtk.SpinButton.new_with_range(0, MAX_STICK_DEADZONE, 1)
            spin.set_numeric(True)
            spin.connect("value-changed", lambda control, name=key:
                         self.save_stick_deadzones({name: control.get_value_as_int()}))
            self.stick_deadzone_panel.pack_start(self.setting_row(title, spin, width=0), False, False, 0)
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
        keyboard = box(spacing=12, classes=("panel",))
        keyboard.pack_start(label(tr("Teclado e mouse"), "panel-title"), False, False, 0)
        self.keyboard_summary = Gtk.FlowBox(homogeneous=True, selection_mode=Gtk.SelectionMode.NONE,
                                            max_children_per_line=2, column_spacing=30, row_spacing=2)
        keyboard.pack_start(self.keyboard_summary, False, False, 0)
        page.pack_start(keyboard, False, False, 0)
        self.refresh_keyboard_summary()
        return self.settings_section("controls", "Controles", page, label(tr(
            "F1 ou Select + Start abre o menu. F3 ou L3 + R3 abre a confirmação para fechar o jogo."), "muted", wrap=True))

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
        rows = [
            (keys("move_up", "move_left", "move_down", "move_right"), tr("Movimentar")),
            (tr("Mouse"), tr("Câmera")) if values["mouse_camera"] else ("", tr("Câmera pelo mouse desativada")),
            (keys("jump"), tr("Pular")), (keys("attack"), tr("Atacar")), (keys("grab"), tr("Agarrar")),
            (keys("action"), tr("Ação / luz da espada")), (keys("weapon_left", "weapon_right"), tr("Trocar arma")),
            (keys("horse"), "Agro"), (keys("look", "camera_reset"), "L1 / L2"), (keys("crouch"), "R2"),
            (keys("start", "select"), "Start / Select"),
            (keys("confirm", "cancel"), tr("Confirmar / voltar nos menus")),
        ]
        if SAVE_STATES_AVAILABLE:
            rows += [("F5", tr("Salvar estado rápido")), ("F8", tr("Carregar estado rápido")),
                     ("F1", tr("Gerenciar estados, configurações e sair")), ("F11", tr("Tela cheia"))]
        for child in self.keyboard_summary.get_children():
            child.destroy()
        for names, action in rows:
            row = box(Gtk.Orientation.HORIZONTAL, 12)
            row.pack_start(label(action, "muted"), True, True, 0)
            if names:
                row.pack_end(label(names, "key-cap"), False, False, 0)
            child = Gtk.FlowBoxChild(can_focus=False)
            child.add(row)
            self.keyboard_summary.add(child)
        self.keyboard_summary.show_all()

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
        self.display_panel = self.graphics_views = self.page_stack()
        for name, view in (("display", self.display_options()), ("quality", self.quality_options()),
                           ("effects", self.effect_options()), ("shaders", self.shader_options())):
            self.graphics_views.add_named(view, name)
        views = self.graphics_tabs = box(Gtk.Orientation.HORIZONTAL, 26, classes=("views",))
        group = None
        for name, title in (("display", "Tela"), ("quality", "Qualidade"), ("effects", "Efeitos"),
                            ("shaders", "Shaders e filtros")):
            button = style(Gtk.RadioButton.new_with_label_from_widget(group, tr(title)), "view")
            button.set_mode(False)
            button.connect("toggled", self.show_graphics_view, name)
            views.pack_start(button, False, False, 0)
            group = button
        page = self.settings_section("graphics", "Gráficos", self.graphics_views, label(tr(
            "Escolha como jogar. As mudanças serão usadas na próxima abertura do jogo."), "muted", wrap=True), views)
        self.refresh_graphics()
        self.refresh_shader()
        return page

    def show_graphics_view(self, button, name):
        if button.get_active():
            self.graphics_views.set_visible_child_name(name)
            adjustment = self.scrollers["graphics"].get_vadjustment()
            adjustment.set_value(adjustment.get_lower())

    def display_options(self):
        page = box()
        def add(*arguments):
            row = self.setting_row(*arguments)
            page.pack_start(row, False, False, 0)
            return row
        self.fullscreen = style(Gtk.ComboBoxText(),"graphics-select")
        for text in (tr("Janela redimensionável"), tr("Tela cheia · resolução do monitor")):
            self.fullscreen.append_text(text)
        add("Modo de exibição", self.fullscreen, "F11 alterna entre janela e tela cheia.")
        aspect_options = Gtk.ListStore(str, bool)
        self.aspect = style(Gtk.ComboBox.new_with_model(aspect_options), "graphics-select")
        aspect_text = Gtk.CellRendererText()
        self.aspect.pack_start(aspect_text, True)
        self.aspect.add_attribute(aspect_text, "text", 0)
        self.aspect.add_attribute(aspect_text, "sensitive", 1)
        for text in (tr("Original 4:3 · preservar proporção"), tr("Esticar · preencher a tela"), tr("Pixels · escala inteira"),
                     tr("Tela larga adaptável")):
            aspect_options.append([text, True])
        add("Proporção", self.aspect,
            "Tela larga adapta a câmera à proporção da tela e preserva a forma da interface.")
        self.window_resolution = style(Gtk.ComboBoxText(), "graphics-select")
        self.window_resolution.append_text(tr("Automática"))
        for width, height in WINDOW_RESOLUTIONS:
            self.window_resolution.append_text(f"{width} × {height}")
        add("Resolução da janela", self.window_resolution)
        self.fsr = self.toggle()
        add("Ativar upscaling AMD FSR 1", self.fsr)
        self.show_fps = self.toggle()
        self.show_fps.connect("toggled", self.save_fps)
        add("Mostrar FPS", self.show_fps)
        page.pack_start(self.game_option("vsync", "Sincronização vertical (VSync)"), False, False, 0)
        page.pack_start(self.game_option("cap30", "Limitar a 30 fps"), False, False, 0)
        page.pack_start(self.game_option("frame_generation", "Geração de quadros", choices=FRAME_GENERATION),
                        False, False, 0)
        self.graphics_api = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, name in zip(GRAPHICS_APIS, (tr("Automático"), "OpenGL", tr("Vulkan · experimental"))):
            self.graphics_api.append(mode, name)
        self.graphics_api.connect("changed", self.save_renderer, "graphics_api", GRAPHICS_APIS)
        add("API gráfica", self.graphics_api, "Automático usa OpenGL. Vulkan requer a edição USA e um driver compatível. "
                                              "Se Vulkan não puder iniciar, o jogo usa OpenGL.")
        self.pal_renderer = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, name in zip(PAL_RENDERERS, ("Automático", "Nativo · experimental", "GS · compatibilidade")):
            self.pal_renderer.append(mode, tr(name))
        self.pal_renderer.connect("changed", self.save_renderer, "pal_renderer", PAL_RENDERERS)
        self.pal_renderer_row = add("Renderizador PAL", self.pal_renderer)
        self.pal_renderer_row.show_all()
        self.pal_renderer_row.set_no_show_all(True)
        self.scan_mode = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, description in zip(SCAN_MODES, ("Padrão do jogo", "Entrelaçado", "Progressivo")):
            self.scan_mode.append(mode, tr(description))
        self.scan_mode.connect("changed", self.save_renderer, "scan_mode", SCAN_MODES)
        add("Modo de varredura do jogo", self.scan_mode)
        self.window_resolution.connect("changed", self.save_graphics)
        self.fsr.connect("toggled", self.save_graphics)
        self.fullscreen.connect("changed", self.save_graphics)
        self.aspect.connect("changed", self.save_graphics)
        return page

    def quality_options(self):
        page = box()
        heading = box(Gtk.Orientation.HORIZONTAL, 8)
        heading.pack_start(label(tr("Perfil gráfico"), "setting-title"), False, False, 0)
        # Named only when no card stands for the current values.
        self.profile_state = label("", "accent")
        heading.pack_start(self.profile_state, False, False, 0)
        page.pack_start(heading, False, False, 0)
        cards = box(Gtk.Orientation.HORIZONTAL, 10, classes=("profiles",))
        cards.set_homogeneous(True)
        self.profile_cards = {}
        for profile, name in GRAPHICS_PROFILES:
            card = style(Gtk.Button(), "profile")
            text = box(spacing=2)
            text.pack_start(label(tr(name), "profile-name"), False, False, 0)
            scale = self.number(DESKTOP_PRESETS[profile][0])
            text.pack_start(label(tr("Resolução {scale}×").format(scale=scale), "small", "muted"), False, False, 0)
            card.add(text)
            card.connect("clicked", lambda _, choice=profile: self.save_quality_profile(choice))
            cards.pack_start(card, True, True, 0)
            self.profile_cards[profile] = card
        page.pack_start(cards, False, False, 0)
        self.quality_help = label("", "small", "muted", wrap=True)
        page.pack_start(self.quality_help, False, False, 0)
        page.pack_start(self.game_option("render_scale", "Resolução interna", step=0.5,
                                         description="Se o jogo estiver lento, reduza este ajuste primeiro."), False, False, 0)
        for key, title, description, choices in (
            ("texture_filter", "Filtro de texturas", "Deixa o chão e as paredes nítidos à distância.",
             ("Mais próximo", "Bilinear", "Trilinear", "Anisotrópico 2×", "Anisotrópico 4×",
              "Anisotrópico 8×", "Anisotrópico 16×")),
            ("model_detail", "Detalhe dos modelos", "Define quando os modelos simplificados aparecem.",
             ("Escolha do jogo", "Mais detalhado", "Máximo")),
            ("water_detail", "Detalhe da água", "Resolução dos reflexos na água.", ("Original", "512 px", "1024 px")),
        ):
            page.pack_start(self.game_option(key, title, choices=choices, description=description), False, False, 0)
        page.pack_start(self.game_option("fxaa", "Suavização de bordas (FXAA)",
                                         description="Reduz o serrilhado nos contornos."), False, False, 0)
        return page

    def effect_options(self):
        page = box()
        for key, title, step in (
            ("exact_alpha", "Transparências precisas", None), ("bloom", "Bloom", None),
            ("bloom_strength", "Força do bloom", 0.02), ("bloom_rounds", "Rodadas de bloom", 1),
            ("bloom_spread", "Espalhamento do bloom", 0.1), ("vertex_fog", "Névoa por distância", None),
            ("fog_amount", "Quantidade de névoa", 0.05), ("smooth_fog", "Névoa suave", None),
            ("zfog", "Névoa de profundidade", None), ("glow", "Brilho das cenas", None),
            ("dof", "Profundidade de campo", None), ("shadows", "Sombras", None), ("particles", "Partículas", None),
            ("screen_blur", "Borrão de tela", None), ("feedback", "Rastro de movimento", None),
            ("reflections", "Reflexos", None), ("refraction", "Refração da água", None),
        ):
            page.pack_start(self.game_option(key, title, step=step), False, False, 0)
        return page

    def shader_options(self):
        panel = box(spacing=15)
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
        panel.pack_start(label(tr("Shaders são copiados para a biblioteca e validados no seu driver.\nDepois da importação, você pode mover o arquivo original."),"small","muted",wrap=True),False,False,0)
        self.video_panel = panel
        return panel

    def game_option(self, key, title, *, choices=None, step=None, description=""):
        if choices is not None:
            widget = style(Gtk.ComboBoxText(), "graphics-select")
            if not isinstance(choices, dict):
                choices = dict(enumerate(choices))
            for value, choice in choices.items():
                widget.append(str(value), tr(choice))
            widget.connect("changed", lambda control: self.save_game_option(key, int(control.get_active_id())))
        elif step is not None:
            _, lower, upper = GAME_SETTINGS[key]
            widget = self.slider(lower, upper, step, lambda value: self.number(round(value, 2))
                                 + ("×" if key == "render_scale" else ""))
            widget.connect("value-changed", self.save_slider, key, lower, step)
        else:
            widget = self.toggle()
            widget.connect("toggled", lambda control: self.save_game_option(key, int(control.get_active())))
        self.game_option_widgets[key] = widget
        return self.setting_row(title, widget, description)

    def save_slider(self, control, key, lower, step):
        # Dragging gives values between the steps.
        value = round(lower + round((control.get_value() - lower) / step) * step, 4)
        if abs(value - control.get_value()) > 1e-6:
            control.set_value(value)
        elif value != self.graphics.game_settings()[key]:
            self.save_game_option(key, value)

    def sync_game_option(self, key, value):
        widget = self.game_option_widgets[key]
        if isinstance(widget, Gtk.Range):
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
            active = self.graphics.quality_profile()
            for profile, card in self.profile_cards.items():
                context = card.get_style_context()
                (context.add_class if profile == active else context.remove_class)("active")
                card.set_sensitive(native)
            self.profile_state.set_text("" if active in self.profile_cards else "· " + self.profile_name())
            self.quality_help.set_text(tr(
                "A qualidade individual usa as mesmas configurações do menu F1."
                if native else "O FXAA também funciona com o renderizador GS."))
        finally:
            self.syncing_display = False
        if hasattr(self, "profile_value"):
            self.profile_value.set_text(self.profile_name())

    def profile_name(self):
        names = {**dict(GRAPHICS_PROFILES + LEGACY_PROFILES), "4": "Personalizado"}
        return tr(names[self.graphics.quality_profile()])

    def save_quality_profile(self, profile):
        if self.busy or self.process or getattr(self, "syncing_display", False):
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
        panel = self.texture_panel = box(spacing=14, classes=("panel",))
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
        return self.settings_section("textures", "Mods de textura", page)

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
        page = box(spacing=22)
        self.preferences_status = label("", "status", wrap=True)
        self.apply_settings_button = style(FocusButton(label=tr("Aplicar")), "play")
        self.apply_settings_button.connect("clicked", self.apply_preferences)
        self.apply_settings_button.set_valign(Gtk.Align.CENTER)
        self.preferences_status.set_xalign(1)
        state = box(Gtk.Orientation.HORIZONTAL, spacing=16)
        state.pack_start(self.preferences_status, True, True, 0)
        state.pack_end(self.apply_settings_button, False, False, 0)

        def section(title, *rows):
            group = box()
            group.pack_start(label(tr(title), "panel-title"), False, False, 4)
            for row in rows:
                group.pack_start(row, False, False, 0)
            page.pack_start(group, False, False, 0)

        self.language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for code, name in LANGUAGES.items():
            self.language_choice.append(code, name)
        self.menu_language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for code, name in MENU_LANGUAGES.items():
            self.menu_language_choice.append(code, tr(name) if code == "0" else name)
        self.campaign_language_choice = style(Gtk.ComboBoxText(), "graphics-select")
        section("Idioma", self.setting_row("Idioma do launcher", self.language_choice),
                self.setting_row("Idioma do menu F1", self.menu_language_choice),
                self.setting_row("Idioma da campanha", self.campaign_language_choice,
                                 "A edição importada determina os idiomas. A escolha vale na próxima abertura do jogo."))
        self.prompts_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for mode, text in (("auto", tr("Automático · último dispositivo usado")),
                           ("playstation", "PlayStation  ✕ ○ □ △"),
                           ("xbox", "Xbox  A B X Y"),
                           ("keyboard", tr("Teclado e mouse"))):
            self.prompts_choice.append(mode, text)
        prompts = self.setting_row("Ícones dos botões no jogo", self.prompts_choice,
            "Os ícones personalizados usam as texturas da edição americana original. A edição PAL e as imagens fixas de alguns tutoriais mantêm os ícones do disco.")
        prompts.set_tooltip_text(tr("No modo Automático, os ícones acompanham o último dispositivo usado durante o jogo. Os atalhos de teclado respeitam seu perfil de controles. A escolha do modo vale na próxima abertura do jogo."))
        self.volume_choice = style(Gtk.ComboBoxText(), "graphics-select")
        for index in range(11):
            self.volume_choice.append_text(f"{index * 10}%")
        self.sound_choice = self.toggle()
        section("Jogo e som", prompts, self.setting_row("Volume do jogo", self.volume_choice),
                self.setting_row("Sons da interface", self.sound_choice))
        self.health_choice, self.grip_choice = self.toggle(), self.toggle()
        section("Assistências (cheats)",
                label(tr("Disponíveis na edição USA. Desligadas por padrão. Aplicadas na próxima abertura do jogo."), "small", "muted", wrap=True),
                self.setting_row("Vida infinita", self.health_choice),
                self.setting_row("Resistência infinita", self.grip_choice))
        page.pack_start(self.portable_settings(), False, False, 0)
        for control in (self.language_choice, self.menu_language_choice, self.campaign_language_choice,
                        self.prompts_choice, self.volume_choice):
            control.connect("changed", self.settings_changed)
        for control in (self.health_choice, self.grip_choice, self.sound_choice):
            control.connect("toggled", self.settings_changed)
        return self.settings_section("settings", "Configurações do launcher", page, action=state)

    def maintenance_page(self):
        self.compile_button = style(FocusButton(label=tr("Compilar / atualizar")), "secondary")
        self.compile_button.set_tooltip_text(tr("Prepara a compilação em segundo plano. Inicie o jogo quando quiser."))
        self.compile_button.connect("clicked", self.compile_game)
        self.more_options = MoreOptions(self)
        return self.settings_section("maintenance", "Manutenção", self.more_options.page)

    def portable_settings(self):
        panel = box(spacing=8, classes=("panel",))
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
        if self.page != "settings" or self.settings_values() == self.saved_settings:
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
        self.version_icon.set_icon("refresh")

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
            self.version_icon.set_icon("alert")
            return False
        self.update = result
        self.version_icon.set_icon("check")
        # The update button takes the place of the installed version.
        self.check_button.set_visible(not result)
        self.update_status_label.get_style_context().remove_class("ready")
        if result:
            self.update_status_label.set_text(tr("Versão {version} disponível.").format(version=result.version))
            self.reset_update_button()
            self.update_button.show()
        else:
            self.update_status_label.set_text(tr("O launcher já está atualizado."))
            self.update_status_label.get_style_context().add_class("ready")
            self.update_button.hide()
        return False

    def reset_update_button(self):
        action = "Baixar AppImage {version}" if self.library.appimage else "Atualizar para {version}"
        self.update_button.set_label(tr(action).format(version=self.update.version))

    def show_release_notes(self, *_):
        update = self.update or installed_release(VERSION)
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
            self.update_button.set_label(tr("Baixando {percent}%").format(percent=int(fraction * 100)))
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
            self.reset_update_button()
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
        page=box(spacing=12)
        page.pack_start(label(tr("Sobre o port"),"section-title"),False,False,0)
        page.pack_start(label(tr("Escolha seu disco uma vez. Nas próximas sessões, é só clicar em jogar."),"lead",wrap=True),False,False,0)
        page.pack_start(label(tr("SUA ROM"), "eyebrow"),False,False,0)
        page.pack_start(label(tr("Compatível com SCUS-97472 (USA) e SCES-53326 (PAL). A primeira preparação compila seu disco localmente. Os próximos acessos reutilizam o cache da edição."),"muted",wrap=True),False,False,0)
        page.pack_start(label(tr("CRÉDITOS"), "eyebrow"),False,False,0)
        page.pack_start(label(tr("Genisson Emilio lidera o desenvolvimento e a manutenção deste port para Windows, Linux e Android. Seu trabalho inclui a integração do runtime, melhorias de renderização e desempenho, controles, launcher, validação e distribuição."), "muted", wrap=True), False, False, 0)
        page.pack_start(label(tr("O port se apoia no trabalho de HenryKun55 e colaboradores no Celosia (GPL-3.0) e de ran-j e colaboradores no PS2Recomp. Tenkaichi3Decomp é uma referência para o PS2. ForbiddenMemoriesPC e CrashBandicootPC são referências para o launcher. Shadow of the Colossus pertence a seus respectivos titulares."), "muted", wrap=True), False, False, 0)
        actions = box(Gtk.Orientation.HORIZONTAL, 10)
        actions.set_margin_top(14)
        page.pack_start(actions, False, False, 0)
        actions.pack_start(self.repository_button(caption=True), False, False, 0)
        install=style(Gtk.Button(label=tr("＋  Adicionar ao menu de aplicativos")),"secondary")
        install.connect("clicked",self.install_menu)
        actions.pack_start(install,False,False,0)
        self.install_status=label(tr("Abra o launcher pelo menu de aplicativos depois de criar o atalho."),"muted",wrap=True)
        page.pack_start(self.install_status,False,False,0)
        return page

    def navigate(self, name):
        if name == self.page:
            return True
        if not self.can_leave_settings():
            return False
        if name == "settings":
            self.reset_settings_form()
        elif name == "graphics":
            self.refresh_graphics()
        elif name == "maintenance":
            self.more_options.refresh()
        elif name == "saves":
            self.refresh_saves()
        if self.page == "home" and self.message and not self.failed:
            # A notice such as "build ready" has been seen.
            self.message = False
            self.refresh_home()
        self.page = name
        if name in self.scrollers:
            adjustment = self.scrollers[name].get_vadjustment()
            adjustment.set_value(adjustment.get_lower())
        self.mark_page()
        self.refresh_achievements()
        return True

    def mark_page(self):
        settings = self.page in SETTINGS_NAMES
        tab = "settings" if settings else self.page
        if settings:
            self.settings_stack.set_visible_child_name(self.page)
        self.stack.set_visible_child_name(tab)
        for buttons, active in ((self.nav, tab), (self.settings_nav, self.page)):
            for name, button in buttons.items():
                context = button.get_style_context()
                (context.add_class if name == active else context.remove_class)("active")

    def refresh_achievements(self, *_):
        if self.page not in ("home", "achievements"):
            return False
        self.achievements.refresh()
        progress, total = self.achievements.progress, len(self.achievements.rows)
        for name, medal in self.medals.items():
            medal.set_unlocked(name in progress)
        defeated = sum(name in progress for name in self.medals if name.startswith("colossus_"))
        self.medals_count.set_text(tr("{unlocked} de {total}").format(
            unlocked=defeated, total=sum(name.startswith("colossus_") for name in self.medals)))
        self.achievements_fact.set_text(tr("{unlocked} de {total}").format(unlocked=len(progress), total=total))
        self.achievements_bar.set_fraction(len(progress) / total if total else 0)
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
        keep_draft = (not syncing and self.page == "settings"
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
        self.message = True
        self.status.set_text(text)
        self.status.set_tooltip_text(text)
        context=self.status.get_style_context()
        context.remove_class("ready"); context.remove_class("error")
        if error: context.add_class("error")
        self.refresh_home()
        return False

    def set_ready(self):
        self.update_save_hint()
        self.update_status(tr("●  Pronto para jogar"))
        self.status.get_style_context().add_class("ready")
        # The play bar shows this state with the details of the disc.
        self.message = False
        self.play_button.set_sensitive(True)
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
        self.refresh_saves()
        self.refresh_home()

    def compile_game(self, *_):
        if self.library.disc and self.navigate("home"):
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
        if not self.navigate("home"): return False
        self.prepare_only = path is None
        self.busy=self.preparing=True; self.failed=False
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
        self.busy=self.preparing=False; self.progress.hide(); self.choose_button.set_sensitive(True)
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
        self.busy=self.opening=True; self.failed=False
        self.play_button.set_sensitive(False); self.choose_button.set_sensitive(False)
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
        self.busy=self.opening=False; self.progress.hide()
        self.prepare_detail.hide()
        if self.closing and (not self.library.appimage or process is None):
            Gtk.main_quit(); return False
        if error:
            self.failed=True; self.choose_button.set_sensitive(True); self.play_button.set_sensitive(True)
            self.display_panel.set_sensitive(True); self.video_panel.set_sensitive(True)
            self.update_status(tr("Não foi possível abrir o jogo."),True); self.error(tr("O jogo não abriu"),error)
        else:
            self.process = process
            self.game_graphics = GameGraphics()
            self.feedback.close()
            self.update_status(tr("●  Jogo em execução"))
            self.message = False
            GLib.timeout_add(300,self.watch_game)
        self.refresh_prepare_controls()
        return False

    def watch_game(self):
        code=self.process.poll()
        if self.game_graphics.active is None:
            self.game_graphics = self.graphics.last_game_api()
            self.refresh_home()
            if self.game_graphics.fallback:
                self.update_status(tr(VULKAN_FALLBACK))
        if code is None: return True
        if self.closing:
            Gtk.main_quit()
            return False
        self.process=None; self.choose_button.set_sensitive(True)
        self.display_panel.set_sensitive(True); self.video_panel.set_sensitive(True)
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

    def refresh_saves(self):
        """Show the current card and whether it can be transferred now."""
        for child in self.saves_holder.get_children():
            child.destroy()
        panel = self.build_saves_panel(self.window)
        self.connect_feedback(panel)
        self.saves_holder.pack_start(panel, False, False, 0)
        panel.show_all()

    def build_saves_panel(self, parent):
        from saves import SaveCards
        cards = SaveCards(self.library)
        page = box(spacing=16)
        page.pack_start(label(tr("Saves"), "section-title"), False, False, 0)
        panel = box(spacing=12, classes=("panel",))
        page.pack_start(panel, False, False, 0)
        panel.pack_start(label(tr("Leve sua aventura para outro PC"), "panel-title"), False, False, 0)
        panel.pack_start(label(tr("Importe seu cartão ou exporte uma cópia para usar em outro computador.\n"
                               "Depois, escolha Carregar jogo no menu do próprio jogo."), "muted", wrap=True), False, False, 0)
        status = label(tr("Cartão 1 disponível.") if cards.card.is_file() else tr("Nenhum cartão salvo neste computador."), "status", wrap=True)
        panel.pack_start(status, False, False, 0)
        row = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        folder = style(Gtk.Button(label=tr("Abrir pasta ↗")), "secondary")
        def open_folder(*_):
            try:
                cards.directory.mkdir(parents=True, exist_ok=True)
                self.open_desktop_path(cards.directory)
            except OSError as exc:
                self.error(tr("Não foi possível abrir a pasta"), str(exc))
        folder.connect("clicked", open_folder)
        row.pack_start(folder, False, False, 0)
        for importing, caption in ((True, tr("Importar cartão…")), (False, tr("Exportar cartão…"))):
            button = style(Gtk.Button(label=caption), "secondary")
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
        location = label(str(cards.directory), "small", "muted", wrap=True)
        location.set_selectable(True)
        location.set_can_focus(False)
        panel.pack_start(location, False, False, 0)
        if SAVE_STATES_AVAILABLE and not self.library.is_pal:
            panel = box(spacing=12, classes=("panel",))
            page.pack_start(panel, False, False, 0)
            panel.pack_start(label(tr("Estados rápidos"), "panel-title"), False, False, 0)
            panel.pack_start(label(tr("Estados rápidos: F5 salva e F8 carrega durante o jogo.\n"
                                   "No menu F1 → Estados, escolha o slot rápido ou um dos cinco slots manuais.\n"
                                   "Os estados salvos continuam compatíveis após atualizações do aplicativo para a mesma edição do jogo. Continue salvando também nos altares."), "muted", wrap=True), False, False, 0)
            states_folder = style(Gtk.Button(label=tr("Abrir pasta dos estados ↗")), "secondary")
            states_folder.set_halign(Gtk.Align.START)
            def open_states_folder(*_):
                try:
                    destination = self.library.player_directory / "savestates"
                    destination.mkdir(parents=True, exist_ok=True)
                    self.open_desktop_path(destination)
                except OSError as exc:
                    self.error(tr("Não foi possível abrir a pasta"), str(exc))
            states_folder.connect("clicked", open_states_folder)
            panel.pack_start(states_folder, False, False, 0)
        return page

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
    parser.add_argument("--page", choices=PAGES + ("more",), default="home", help=argparse.SUPPRESS)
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
