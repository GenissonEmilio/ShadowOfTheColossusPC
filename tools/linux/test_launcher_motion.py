#!/usr/bin/env python3
"""ROM-free GTK smoke test for launcher focus motion and the side menu.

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

from main import Gdk, GLib, Gtk, Launcher, controller_focus
from model import atomic_json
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
        for button in (app.nav['achievements'], app.nav['settings'], app.nav['about'],
                       app.exit_button, app.check_button):
            name = button.get_accessible().get_name()
            image = button.get_child().get_children()[0]
            assert isinstance(image, Gtk.Image), name
            pixbuf = image.get_pixbuf()
            assert pixbuf.get_has_alpha(), name
            pixels = pixbuf.get_pixels()
            stride = pixbuf.get_rowstride()
            width, height = pixbuf.get_width(), pixbuf.get_height()
            assert all(pixels[y * stride + x * 4 + 3] == 0
                       for x in (0, width - 1) for y in (0, height - 1)), name
            assert any(max(pixels[y * stride + 3:y * stride + width * 4:4]) > 230
                       for y in range(height)), name

        window = app.window
        window.present()
        app.choose_button.grab_focus()
        card = app.menu_button
        settle(lambda: window.is_active() and card.get_mapped() and card.progress == 0,
               'Launcher did not acquire focus with the unfocused card at rest')
        before = settled_allocation(card)
        card.grab_focus()
        settle(lambda: 0 < card.progress < 1, 'Focused card did not animate through an intermediate state')
        during = allocation(card)
        settle(lambda: card.progress == 1, 'Focused card did not reach its final size')
        after = settled_allocation(card)
        assert before == during == after, (
            f'The animation shifted the card hitbox or layout (x, y, width, height): '
            f'before={before}, during={during}, after={after}'
        )
        app.choose_button.grab_focus()
        settle(lambda: 0 < card.progress < 1, 'Unfocused card did not animate through an intermediate state')
        settle(lambda: card.progress == 0, 'Unfocused card did not return to its resting size')

        pointer(card, Gdk.EventType.ENTER_NOTIFY)
        assert window.get_focus() == app.choose_button, 'Hover moved keyboard focus'
        settle(lambda: card.progress == 1, 'Pointer hover did not grow the card')
        pointer(card, Gdk.EventType.LEAVE_NOTIFY)
        settle(lambda: card.progress == 0, 'Pointer leave did not shrink the card')
        click(window, app.menu_button)
        settle(lambda: app.menu_open and app.menu_revealer.get_child_revealed()
               and app.menu_overlay.get_child_revealed(),
               'Pointer click did not open the side menu')
        assert window.get_focus() == app.menu_buttons['home'], 'Opening the menu did not focus the current page'
        shade = app.menu_overlay.get_child()
        click(window, shade, (shade.get_allocated_width() - 20, shade.get_allocated_height() // 2))
        settle(lambda: not app.menu_open and not app.menu_overlay.get_mapped() and not app.menu_revealer.get_mapped(),
               'Clicking the dimmed background did not close the side menu')
        click(window, app.more_button)
        assert app.more_open and app.stack.get_visible_child_name() == 'home'
        assert 'more' not in app.nav and 'more' not in app.menu_buttons
        assert not app.content_root.is_sensitive()
        assert not app.more_popup.get_child_revealed(), 'Pop-up skipped its opening animation'
        settle(app.more_popup.get_child_revealed, 'More Options did not finish opening')
        assert app.more_options.reset_button in controller_focus.focusables(app.more_popup)
        assert not app.more_options.verify_button.is_sensitive(), 'Verify enabled with no disc'
        assert window.get_focus().is_ancestor(app.more_options.page)
        assert app.choose_button not in controller_focus.focusables(window)
        click(window, app.more_shade, (15, app.more_shade.get_allocated_height() // 2))
        settle(lambda: not app.more_open and not app.more_popup.get_mapped(),
               'Clicking the background did not close More Options')
        assert window.get_focus() == app.more_button

        app.choose_button.grab_focus()
        assert key(window, Gdk.KEY_F1), 'The launcher did not handle the menu shortcut'
        assert app.menu_open and app.menu_revealer.get_reveal_child()
        assert not app.menu_revealer.get_child_revealed(), 'Menu skipped its opening animation'
        settle(app.menu_revealer.get_child_revealed, 'Side menu did not finish opening')
        assert window.get_focus() == app.menu_buttons['home']
        assert not app.content_root.is_sensitive(), 'The background stayed interactive while the menu was open'
        assert app.choose_button not in controller_focus.focusables(window)
        app.choose_button.grab_focus()
        assert window.get_focus() == app.menu_buttons['home'], 'Focus escaped to the menu background'
        assert key(window, Gdk.KEY_Down), 'The launcher did not handle Down in the menu'
        assert window.get_focus() == app.menu_buttons['graphics'], 'Down did not navigate within the menu'
        assert key(window, Gdk.KEY_Escape), 'The launcher did not handle Escape in the menu'
        assert not app.menu_open and not app.menu_revealer.get_reveal_child()
        assert app.menu_panel.get_mapped(), 'Menu skipped its closing animation'
        assert not set(app.menu_buttons.values()).intersection(controller_focus.focusables(window)), \
            'The closing menu still accepted navigation focus'
        settle(lambda: not app.menu_revealer.get_child_revealed() and not app.menu_overlay.get_child_revealed(),
               'Side menu did not finish closing')
        assert window.get_focus() == app.choose_button, 'Canceling the menu did not restore the previous focus'
        assert app.stack.get_visible_child_name() == 'home', 'Canceling the menu selected a page'

        assert key(window, Gdk.KEY_F1)
        settle(app.menu_revealer.get_child_revealed, 'Side menu did not reopen')
        assert key(window, Gdk.KEY_Down)
        assert key(window, Gdk.KEY_Return), 'The launcher did not handle Enter in the menu'
        assert app.menu_open and app.menu_popup.get_mapped()
        assert app.menu_page[0] == 'graphics'
        assert app.aspect.is_ancestor(app.menu_popup)
        assert window.get_focus() == app.menu_page_back
        assert not set(app.menu_buttons.values()).intersection(controller_focus.focusables(window))
        assert key(window, Gdk.KEY_Page_Down)
        assert app.menu_page[0] == 'textures'
        assert window.get_focus() == app.menu_tab_buttons['textures']
        app.gamepad_action(window, 'back')
        assert app.menu_open and not app.menu_popup.get_mapped()
        assert window.get_focus() == app.menu_buttons['graphics']
        assert key(window, Gdk.KEY_Escape), 'The launcher did not handle Escape after returning to the menu'
        assert app.stack.get_visible_child_name() == 'home'
        assert app.gamepad_hint.get_text(), 'The launcher did not show input hints'

        app.set_menu_open(True)
        app.set_menu_open(False)
        settle(lambda: not app.menu_overlay.get_mapped() and not app.menu_revealer.get_mapped(),
               'An interrupted opening left the menu input windows mapped')

        pointer(card, Gdk.EventType.LEAVE_NOTIFY)
        settle(lambda: card.progress == 0 and not card._tick, 'Menu button did not return to rest')
        Gtk.Settings.get_default().set_property('gtk-enable-animations', False)
        card.grab_focus()
        assert card.progress == 1 and not card._tick, 'Reduced motion still animated focus'
        app.choose_button.grab_focus()
        assert card.progress == 0 and not card._tick, 'Reduced motion still animated unfocus'
        assert key(window, Gdk.KEY_F1)
        assert app.menu_revealer.get_child_revealed() and app.menu_overlay.get_child_revealed(), \
            'Reduced motion still animated the menu opening'
        assert key(window, Gdk.KEY_Escape)
        assert not app.menu_revealer.get_child_revealed() and not app.menu_overlay.get_child_revealed(), \
            'Reduced motion still animated the menu closing'
        controller_focus.grab(app.more_button)
        assert key(window, Gdk.KEY_Return)
        assert app.more_open and app.more_popup.get_child_revealed()
        assert app.stack.get_visible_child_name() == 'home'
        assert app.more_button.activation == 0 and not app.more_button._tick
        assert key(window, Gdk.KEY_Escape)
        assert not app.more_popup.get_mapped() and window.get_focus() == app.more_button
        click(window, app.more_button)
        toplevels = set(Gtk.Window.list_toplevels())
        launcher_size = window.get_size()
        more = app.more_options
        controller_focus.grab(more.saves_button)
        settled_allocation(more.saves_button)
        click(window, more.saves_button)
        assert more.saves_panel.is_ancestor(more.page)
        settled_allocation(more.saves_panel)
        assert app.more_open and app.more_popup.get_mapped()
        assert set(Gtk.Window.list_toplevels()) == toplevels, 'My saves opened a separate window'
        assert window.get_size() == launcher_size, 'My saves changed the launcher size'
        assert window.get_focus() == more.back_button
        assert not app.content_root.is_sensitive()
        assert key(window, Gdk.KEY_Escape)
        assert app.more_open and more.views.get_visible_child() == more.actions
        assert window.get_focus() == more.saves_button
        assert key(window, Gdk.KEY_Return)
        settled_allocation(more.back_button)
        click(window, more.back_button)
        assert app.more_open and more.views.get_visible_child() == more.actions
        assert window.get_focus() == more.saves_button
        settled_allocation(app.more_options.close_button)
        click(window, app.more_options.close_button)
        settle(lambda: not app.more_popup.get_mapped(), 'Closed pop-up is still mapped')
        assert not app.more_open and window.get_focus() == app.more_button

        # Preferences reached through actual pointer hit testing, including the
        # toggles below a scroll boundary. Verify the resulting game process
        # environment rather than only the selected widgets.
        settled_allocation(app.nav['settings'])
        visible_rail = [name for name, button in app.nav.items() if button.get_visible()]
        toplevels = set(Gtk.Window.list_toplevels())
        launcher_size = window.get_size()
        click(window, app.nav['settings'])
        settled_allocation(app.menu_page_scroll)
        assert app.stack.get_visible_child_name() == 'home'
        assert app.menu_page[0] == 'settings'
        assert app.health_choice.is_ancestor(app.menu_popup)
        assert not app.health_choice.get_active() and not app.grip_choice.get_active()
        assert not app.health_choice.is_sensitive() and not app.grip_choice.is_sensitive()
        assert not app.menu_revealer.get_mapped()
        assert window.get_focus() == app.menu_page_back
        assert key(window, Gdk.KEY_ISO_Left_Tab, Gdk.ModifierType.SHIFT_MASK)
        assert controller_focus.focus_widget(window) == list(controller_focus.focusables(app.menu_popup))[-1]
        assert key(window, Gdk.KEY_Tab)
        assert window.get_focus() == app.menu_page_back
        assert [name for name, button in app.nav.items() if button.get_visible()] == visible_rail
        assert set(Gtk.Window.list_toplevels()) == toplevels
        assert window.get_size() == launcher_size
        assert tuple(app.menu_tab_buttons) == ('settings', 'graphics', 'textures', 'controls')
        assert all(button.get_mapped() for button in app.menu_tab_buttons.values())
        click(window, app.menu_tab_buttons['graphics'])
        assert app.menu_page[0] == 'graphics' and app.aspect.is_ancestor(app.menu_popup)
        assert key(window, Gdk.KEY_Page_Down)
        assert app.menu_page[0] == 'textures' and app.texture_panel.is_ancestor(app.menu_popup)
        assert key(window, Gdk.KEY_Page_Down)
        assert app.menu_page[0] == 'controls' and app.controller_detection.is_ancestor(app.menu_popup)
        assert key(window, Gdk.KEY_Page_Down)
        assert app.menu_page[0] == 'settings' and app.health_choice.is_ancestor(app.menu_popup)
        assert [name for name, button in app.nav.items() if button.get_visible()] == visible_rail
        assert key(window, Gdk.KEY_Escape)
        assert not app.menu_open and window.get_focus() == app.nav['settings']

        # More Options still opens over pages reached through the tab shortcuts.
        app.navigate('settings')
        settled_allocation(app.more_button)
        click(window, app.more_button)
        assert app.more_open and app.stack.get_visible_child_name() == 'settings'
        assert key(window, Gdk.KEY_Escape)
        assert app.stack.get_visible_child_name() == 'settings'
        (data / BOOT).touch()
        app.library.state['disc'] = BOOT
        app.refresh_prepare_controls()
        assert key(window, Gdk.KEY_F1)
        assert key(window, Gdk.KEY_Return)
        assert app.menu_page[0] == 'settings'
        assert app.stack.get_visible_child_name() == 'settings'
        settled_allocation(app.menu_page_scroll)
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
        assert app.menu_page[0] == 'settings' and app.menu_popup.get_mapped()
        assert app.prompts_choice.get_active_id() == 'xbox'
        assert app.volume_choice.get_active() == changed_volume
        respond_to_preferences_warning(window, lambda: key(window, Gdk.KEY_Escape), Gtk.ResponseType.CANCEL)
        assert app.menu_page[0] == 'settings' and app.menu_popup.get_mapped()
        assert app.prompts_choice.get_active_id() == 'xbox'
        respond_to_preferences_warning(window, lambda: app.gamepad_action(window, 'back'), Gtk.ResponseType.REJECT)
        settle(lambda: app.menu_page is None and not app.menu_popup.get_mapped(),
               'Discarding changes did not close Settings')
        assert preferences_path.read_bytes() == saved_preferences
        assert key(window, Gdk.KEY_Return)
        assert app.menu_page[0] == 'settings' and app.prompts_choice.get_active_id() == 'auto'
        assert app.volume_choice.get_active() == saved_volume
        assert app.campaign_language_choice.get_active_id() == 'auto'
        assert app.campaign_language_choice.set_active_id('en')
        assert app.graphics.campaign_language() == saved_campaign
        respond_to_preferences_warning(window, lambda: key(window, Gdk.KEY_Page_Down), Gtk.ResponseType.REJECT)
        assert app.menu_page[0] == 'graphics' and app.menu_popup.get_mapped()
        click(window, app.menu_tab_buttons['settings'])
        assert app.menu_page[0] == 'settings' and app.prompts_choice.get_active_id() == 'auto'
        assert app.campaign_language_choice.get_active_id() == 'auto'
        assert preferences_path.read_bytes() == saved_preferences

        apply = app.apply_settings_button
        assert apply.get_mapped() and not apply.is_ancestor(app.menu_page_scroll)
        top = settled_allocation(apply)
        position = apply.translate_coordinates(app.menu_popup, 0, 0)
        scroll = app.menu_page_scroll.get_vadjustment()
        scroll.set_value(scroll.get_lower())
        language_y = app.language_choice.translate_coordinates(app.menu_popup, 0, 0)[1]
        bottom = scroll.get_upper() - scroll.get_page_size()
        assert bottom > scroll.get_lower(), 'Settings did not overflow the popup viewport'
        scroll.set_value(bottom)
        settle(lambda: app.language_choice.translate_coordinates(app.menu_popup, 0, 0)[1] < language_y,
               'Settings content did not move when scrolled')
        # Keep the scrollbar position while validating that Apply remains reachable.
        assert settled_allocation(apply) == top and apply.get_mapped()
        assert apply.translate_coordinates(app.menu_popup, 0, 0) == position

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
        assert app.menu_page[0] == 'settings' and app.menu_popup.get_mapped()
        assert not apply.is_sensitive(), 'Apply stayed enabled after saving all changes'
        assert key(window, Gdk.KEY_Escape)
        settle(lambda: app.menu_page is None and not app.menu_popup.get_mapped(),
               'Settings did not close after applying changes')
        assert window.get_focus() == app.menu_buttons['settings'], 'Closing Settings did not restore side menu focus'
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

        app.open_rail_page(app.nav['controls'], 'controls')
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
            raise SystemExit('Launcher focus motion and side menu smoke test failed')
    print('Passed: launcher motion, navigation, More Options, and Settings scroll, discard and apply')
