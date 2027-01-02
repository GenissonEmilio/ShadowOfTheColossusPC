#!/usr/bin/env python3
"""ROM-free GTK smoke test for launcher focus motion, tabs and settings.

xvfb-run -a /usr/bin/python3 tools/linux/test_launcher_motion.py --source --out DIR
xvfb-run -a python3 tools/linux/test_launcher_motion.py --program PATH --out DIR
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile


PROBE = r'''
import argparse
from pathlib import Path
import sys
import time
import traceback

from main import Gdk, GdkPixbuf, GLib, Gtk, Launcher, PAGES, controller_focus
from model import assets_directory, atomic_json
from pipeline import BOOT
import json


def settle(predicate, description):
    deadline = time.monotonic() + 3
    context = GLib.MainContext.default()
    while time.monotonic() < deadline:
        while context.pending():
            context.iteration(False)
            if predicate():
                return
        if predicate():
            return
        time.sleep(.005)
    raise AssertionError(description)


def allocation(widget):
    rectangle = widget.get_allocation()
    return rectangle.x, rectangle.y, rectangle.width, rectangle.height


def settled_allocation(widget):
    frames = []

    def sample(_widget, _clock):
        frames.append(allocation(widget))
        return True

    tick = widget.add_tick_callback(sample)
    try:
        # Active and mapped can precede the initial Win32 configure and allocation.
        settle(lambda: len(frames) >= 3 and frames[-3] == frames[-2] == frames[-1]
               and min(frames[-1][2:]) > 1, 'Card geometry did not settle across three GTK frames')
        return frames[-1]
    finally:
        widget.remove_tick_callback(tick)


def key(window, keyval, state=0):
    event = Gdk.Event.new(Gdk.EventType.KEY_PRESS)
    event.key.window = window.get_window()
    event.key.send_event = True
    event.key.keyval = keyval
    event.key.state = state
    return window.emit('key-press-event', event)


def respond_to_preferences_warning(window, action, response):
    dialogs = []
    ran = False

    def respond():
        nonlocal ran
        ran = True
        for dialog in Gtk.Window.list_toplevels():
            if isinstance(dialog, Gtk.Dialog) and dialog.get_mapped():
                dialogs.append((isinstance(dialog, Gtk.MessageDialog), dialog.get_modal(),
                                dialog.get_transient_for() == window,
                                dialog.get_widget_for_response(response) is not None))
                dialog.response(response)
        return False

    # The user action blocks in Gtk.Dialog.run until the nested loop handles the response.
    source = GLib.idle_add(respond)
    try:
        action()
    finally:
        if not ran:
            GLib.source_remove(source)
    assert dialogs == [(True, True, True, True)], 'Expected a modal unsaved settings warning'


def pointer(widget, kind):
    window = widget.get_event_window() if isinstance(widget, Gtk.Button) else widget.get_window()
    event = Gdk.Event.new(kind)
    event.window = window
    event.send_event = True
    event.set_device(widget.get_display().get_default_seat().get_pointer())
    if kind in (Gdk.EventType.ENTER_NOTIFY, Gdk.EventType.LEAVE_NOTIFY):
        event.crossing.mode = Gdk.CrossingMode.NORMAL
        event.crossing.detail = Gdk.NotifyType.NONLINEAR
    else:
        event.button.button = 1
        event.button.x = widget.get_allocated_width() / 2
        event.button.y = widget.get_allocated_height() / 2
    widget.event(event)


def click(window, widget, position=None):
    display = window.get_display()
    if display.__gtype__.name != 'GdkX11Display':
        pointer(widget, Gdk.EventType.ENTER_NOTIFY)
        pointer(widget, Gdk.EventType.BUTTON_PRESS)
        pointer(widget, Gdk.EventType.BUTTON_RELEASE)
        return

    # Resolve the recipient from the screen position. Emitting events directly
    # on a button bypasses overlapping GDK input windows.
    x, y = position or (widget.get_allocated_width() // 2, widget.get_allocated_height() // 2)
    x, y = widget.translate_coordinates(window, x, y)
    _, origin_x, origin_y = window.get_window().get_origin()
    root_x, root_y = origin_x + x, origin_y + y
    device = display.get_default_seat().get_pointer()
    device.warp(window.get_screen(), root_x, root_y)
    display.sync()
    hit, hit_x, hit_y = device.get_window_at_position()
    expected = widget.get_event_window() if isinstance(widget, Gtk.Button) else widget.get_window()
    assert hit == expected, f'Pointer does not reach {widget.get_name()} at ({root_x}, {root_y})'

    for kind in (Gdk.EventType.BUTTON_PRESS, Gdk.EventType.BUTTON_RELEASE):
        event = Gdk.Event.new(kind)
        event.window = hit
        event.set_device(device)
        event.set_source_device(device)
        event.button.button = 1
        event.button.x, event.button.y = hit_x, hit_y
        event.button.x_root, event.button.y_root = root_x, root_y
        Gtk.main_do_event(event)


def probe(out):
    data = out / 'profile'
    args = argparse.Namespace(data_dir=data, page='home', rom=None, test_game=False,
                              screenshot=None, no_update_check=True)
    atomic_json(data / 'launcher-preferences.json', {'language': 'en', 'ui_sounds': False})
    Gtk.Settings.get_default().set_property('gtk-enable-animations', True)
    app = Launcher(args)
    GLib.source_remove(app.gamepad_timer)
    try:
        # Every icon has transparent corners and an opaque drawing.
        for path in sorted((assets_directory() / 'icons').glob('*.png')):
            pixbuf = GdkPixbuf.Pixbuf.new_from_file(str(path))
            assert pixbuf.get_has_alpha(), path.name
            pixels = pixbuf.get_pixels()
            stride = pixbuf.get_rowstride()
            width, height = pixbuf.get_width(), pixbuf.get_height()
            assert all(pixels[y * stride + x * 4 + 3] == 0
                       for x in (0, width - 1) for y in (0, height - 1)), path.name
            assert any(max(pixels[y * stride + 3:y * stride + width * 4:4]) > 230
                       for y in range(height)), path.name

        window = app.window
        window.present()
        assert set(app.nav) == {'home', 'achievements', 'saves', 'settings', 'about'}
        assert app.choose_button.get_visible() and not app.play_button.get_visible(), 'No disc: the play button shows'
        app.choose_button.grab_focus()
        card = app.presentation_button
        settle(lambda: window.is_active() and card.get_mapped() and card.progress == 0,
               'Launcher did not acquire focus with the unfocused button at rest')
        before = settled_allocation(card)
        card.grab_focus()
        settle(lambda: 0 < card.progress < 1, 'Focused button did not animate through an intermediate state')
        during = allocation(card)
        settle(lambda: card.progress == 1, 'Focused button did not reach its final size')
        after = settled_allocation(card)
        assert before == during == after, (
            f'The animation shifted the button hitbox or layout (x, y, width, height): '
            f'before={before}, during={during}, after={after}'
        )
        app.choose_button.grab_focus()
        settle(lambda: 0 < card.progress < 1, 'Unfocused button did not animate through an intermediate state')
        settle(lambda: card.progress == 0, 'Unfocused button did not return to its resting size')

        pointer(card, Gdk.EventType.ENTER_NOTIFY)
        assert window.get_focus() == app.choose_button, 'Hover moved keyboard focus'
        settle(lambda: card.progress == 1, 'Pointer hover did not grow the button')
        pointer(card, Gdk.EventType.LEAVE_NOTIFY)
        settle(lambda: card.progress == 0, 'Pointer leave did not shrink the button')

        # Tabs with the pointer, then the settings shortcut and Page Up/Down.
        toplevels = set(Gtk.Window.list_toplevels())
        launcher_size = window.get_size()
        for name in ('achievements', 'saves', 'about', 'home'):
            settled_allocation(app.nav[name])
            click(window, app.nav[name])
            assert app.page == name and app.stack.get_visible_child_name() == name
            assert app.nav[name].get_style_context().has_class('active')
            settle(lambda: not app.stack.get_transition_running(), 'The page transition did not finish')
        app.choose_button.grab_focus()
        assert key(window, Gdk.KEY_F1), 'The launcher did not handle the settings shortcut'
        assert app.page == 'settings' and app.stack.get_visible_child_name() == 'settings'
        assert window.get_focus() == app.settings_nav['settings']
        assert app.nav['settings'].get_style_context().has_class('active')
        assert key(window, Gdk.KEY_F1) and app.page == 'home', 'F1 did not return to the game'
        assert window.get_focus() == app.choose_button
        seen = []
        for _ in PAGES:
            assert key(window, Gdk.KEY_Page_Down)
            seen.append(app.page)
        assert seen == [*PAGES[1:], PAGES[0]], seen
        assert key(window, Gdk.KEY_Page_Up) and app.page == PAGES[-1]
        assert key(window, Gdk.KEY_Escape) and app.page == 'home', 'Escape did not return to the game'
        assert app.gamepad_hint.get_text(), 'The launcher did not show input hints'
        assert set(Gtk.Window.list_toplevels()) == toplevels, 'A page opened a separate window'
        assert window.get_size() == launcher_size, 'A page changed the launcher size'

        # Maintenance and saves without a disc.
        app.navigate('maintenance')
        assert app.more_options.reset_button in controller_focus.focusables(window)
        assert not app.more_options.verify_button.is_sensitive(), 'Verify enabled with no disc'
        assert not app.compile_button.is_sensitive(), 'Compile enabled with no disc'
        app.navigate('saves')
        assert app.saves_holder.get_children(), 'The saves page is empty'

        # The header keeps its bars, and the focus, in and out of full screen.
        app.navigate('home')
        app.choose_button.grab_focus()
        app.set_presentation(True)
        assert app.tabs_bar.is_ancestor(app.fullscreen_bar) and app.exit_button.get_visible()
        assert app.nav['about'] in controller_focus.focusables(window)
        assert window.get_focus() == app.choose_button
        app.set_presentation(False)
        assert app.tabs_bar.is_ancestor(app.header) and not app.exit_button.get_visible()
        assert app.nav['about'] in controller_focus.focusables(window)

        app.choose_button.grab_focus()
        settle(lambda: card.progress == 0 and not card._tick, 'The button did not return to rest')
        Gtk.Settings.get_default().set_property('gtk-enable-animations', False)
        card.grab_focus()
        assert card.progress == 1 and not card._tick, 'Reduced motion still animated focus'
        app.choose_button.grab_focus()
        assert card.progress == 0 and not card._tick, 'Reduced motion still animated unfocus'

        # Preferences reached through actual pointer hit testing, including the
        # toggles below a scroll boundary. Verify the resulting game process
        # environment rather than only the selected widgets.
        settled_allocation(app.nav['settings'])
        click(window, app.nav['settings'])
        settings_scroll = app.scrollers['settings']
        settled_allocation(settings_scroll)
        assert app.page == 'settings' and app.health_choice.is_ancestor(app.settings_stack)
        assert not app.health_choice.get_active() and not app.grip_choice.get_active()
        assert not app.health_choice.is_sensitive() and not app.grip_choice.is_sensitive()
        assert tuple(app.settings_nav) == ('settings', 'graphics', 'textures', 'controls', 'maintenance')
        assert all(button.get_mapped() for button in app.settings_nav.values())
        for name, widget in (('graphics', app.aspect), ('textures', app.texture_panel),
                             ('controls', app.controller_detection), ('settings', app.health_choice)):
            click(window, app.settings_nav[name])
            assert app.page == name and app.settings_stack.get_visible_child_name() == name
            settled_allocation(widget)
            assert widget.get_mapped(), name
        assert key(window, Gdk.KEY_Escape) and app.page == 'home'

        (data / BOOT).touch()
        app.library.state['disc'] = BOOT
        app.refresh_prepare_controls()
        assert key(window, Gdk.KEY_F1) and app.page == 'settings'
        settled_allocation(settings_scroll)
        assert app.preferences['button_prompts'] == 'auto'
        app.last_input_style = 'xbox'
        assert 'LB/RB' in app.controller_hint_text()
        app.last_input_style = 'playstation'
        assert 'L1/R1' in app.controller_hint_text()
        key(window, Gdk.KEY_Shift_L)
        assert 'Enter' in app.controller_hint_text()
        assert app.health_choice.is_sensitive() and app.grip_choice.is_sensitive()
        preferences_path = data / 'launcher-preferences.json'
        saved_preferences = preferences_path.read_bytes()
        saved_volume = app.volume_choice.get_active()
        changed_volume = saved_volume - 1 if saved_volume > 0 else 1
        saved_campaign = app.graphics.campaign_language()
        assert app.prompts_choice.set_active_id('xbox')
        app.volume_choice.set_active(changed_volume)
        assert int(app.graphics.game_settings()['volume']) == saved_volume
        respond_to_preferences_warning(window, lambda: key(window, Gdk.KEY_Page_Down), Gtk.ResponseType.CANCEL)
        assert app.page == 'settings'
        assert app.prompts_choice.get_active_id() == 'xbox'
        assert app.volume_choice.get_active() == changed_volume
        respond_to_preferences_warning(window, lambda: key(window, Gdk.KEY_Escape), Gtk.ResponseType.CANCEL)
        assert app.page == 'settings'
        assert app.prompts_choice.get_active_id() == 'xbox'
        respond_to_preferences_warning(window, lambda: app.gamepad_action(window, 'back'), Gtk.ResponseType.REJECT)
        assert app.page == 'home', 'Discarding changes did not leave Settings'
        assert preferences_path.read_bytes() == saved_preferences
        assert key(window, Gdk.KEY_F1)
        assert app.page == 'settings' and app.prompts_choice.get_active_id() == 'auto'
        assert app.volume_choice.get_active() == saved_volume
        assert app.campaign_language_choice.get_active_id() == 'auto'
        assert app.campaign_language_choice.set_active_id('en')
        assert app.graphics.campaign_language() == saved_campaign
        respond_to_preferences_warning(window, lambda: key(window, Gdk.KEY_Page_Down), Gtk.ResponseType.REJECT)
        assert app.page == 'graphics'
        click(window, app.settings_nav['settings'])
        assert app.page == 'settings' and app.prompts_choice.get_active_id() == 'auto'
        assert app.campaign_language_choice.get_active_id() == 'auto'
        assert preferences_path.read_bytes() == saved_preferences

        apply = app.apply_settings_button
        assert apply.get_mapped() and not apply.is_ancestor(settings_scroll)
        top = settled_allocation(apply)
        position = apply.translate_coordinates(app.settings_stack, 0, 0)
        scroll = settings_scroll.get_vadjustment()
        scroll.set_value(scroll.get_lower())
        language_y = app.language_choice.translate_coordinates(app.settings_stack, 0, 0)[1]
        bottom = scroll.get_upper() - scroll.get_page_size()
        assert bottom > scroll.get_lower(), 'Settings did not overflow the viewport'
        scroll.set_value(bottom)
        settle(lambda: app.language_choice.translate_coordinates(app.settings_stack, 0, 0)[1] < language_y,
               'Settings content did not move when scrolled')
        # Keep the scrollbar position while validating that Apply remains reachable.
        assert settled_allocation(apply) == top and apply.get_mapped()
        assert apply.translate_coordinates(app.settings_stack, 0, 0) == position

        assert app.campaign_language_choice.set_active_id('en')
        app.volume_choice.set_active(changed_volume)
        for mode in ('auto', 'playstation', 'xbox', 'keyboard'):
            assert app.prompts_choice.set_active_id(mode), mode
        controller_focus.grab(app.health_choice)
        settled_allocation(app.health_choice)
        click(window, app.health_choice)
        controller_focus.grab(app.grip_choice)
        settled_allocation(app.grip_choice)
        click(window, app.grip_choice)
        click(window, apply)
        assert app.page == 'settings'
        assert not apply.is_sensitive(), 'Apply stayed enabled after saving all changes'
        assert key(window, Gdk.KEY_Escape)
        assert app.page == 'home', 'Settings did not close after applying changes'
        values = json.loads(preferences_path.read_text(encoding='utf-8'))
        assert (values['button_prompts'], values['infinite_health'], values['infinite_grip']) == ('keyboard', True, True)
        assert int(app.graphics.game_settings()['volume']) == changed_volume
        assert app.graphics.campaign_language() == 'en'
        env = app.library.game_environment()
        assert (env['SOTC_BUTTON_PROMPTS'], env['SOTC_INFINITE_HEALTH'], env['SOTC_INFINITE_GRIP']) == ('keyboard', '1', '1')
        assert app.last_input_style == 'keyboard'
        assert not app.library.config.exists(), 'Preferences changed disc/progress state'
        (out / 'adaptive-preferences.json').write_text(json.dumps({'mouse_confirm': True, 'modes': 4,
             'health_and_grip_persisted': True, 'environment_verified': True}))

        app.open_page('controls')
        left = app.stick_deadzones['left_stick_deadzone']
        right = app.stick_deadzones['right_stick_deadzone']
        settle(lambda: left.get_mapped() and right.get_mapped(), 'Stick controls did not open')
        assert (left.get_value_as_int(), right.get_value_as_int()) == (18, 18)
        left.set_value(0)
        right.set_value(47)
        stored = json.loads(preferences_path.read_text(encoding='utf-8'))
        assert (stored['left_stick_deadzone'], stored['right_stick_deadzone']) == (0, 47)
        assert app.reset_stick_deadzones.is_sensitive()
        app.reset_stick_deadzones.clicked()
        assert (left.get_value_as_int(), right.get_value_as_int()) == (18, 18)
        assert not app.reset_stick_deadzones.is_sensitive()
    finally:
        app.gamepad.suspend()
        app.window.destroy()


out = Path(sys.argv[1])
try:
    probe(out)
except Exception:
    (out / 'error.log').write_text(traceback.format_exc(), encoding='utf-8')
    raise SystemExit(1)
(out / 'passed').touch()
'''


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--program', type=Path)
    mode.add_argument('--source', action='store_true')
    parser.add_argument('--out', type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out) as temporary:
        out = Path(temporary).resolve()
        source = out / 'source' / 'tools'
        source.mkdir(parents=True)
        (source / 'funcmap_elf.py').write_text(PROBE, encoding='utf-8')
        program = args.program.resolve() if args.program else Path(__file__).resolve().parents[1] / 'desktop/main.py'
        command = [str(program)] if args.program else [sys.executable, str(program)]
        result = subprocess.run([*command, '--pipeline-helper', str(source.parent), 'funcmap_elf', str(out),
                                 '--data-dir', str(out)], timeout=45)
        if result.returncode or not (out / 'passed').is_file():
            for log in ('error.log', 'last-launcher.log'):
                if (out / log).is_file():
                    print((out / log).read_text(encoding='utf-8'), file=sys.stderr)
            raise SystemExit('Launcher focus motion and navigation smoke test failed')
    print('Passed: launcher motion, tabs, full screen, and Settings scroll, discard and apply')
