"""GTK editor for the persistent desktop input profile."""
from language import translate as tr
from gi.repository import Gdk, Gtk
from controls import ACTIONS, DEFAULTS, Controls, binding_label, valid_binding
from input_preview import InputPreview


MOUSE_BINDINGS = {1: -1, 3: -2, 2: -3, 8: -4, 9: -5, 10: -6, 11: -7}
GROUPS = (
    ("Wander e Agro", (0, 9), 0),
    ("Câmera", (20, 24), 0),
    ("Botões e direcionais", (9, 20), 1),
    ("Menus", (24, 26), 1),
)


def key_code(event):
    name = Gdk.keyval_name(event.keyval) or ""
    special = {"space": 32, "Escape": 256, "Return": 257, "Tab": 258,
               "ISO_Left_Tab": 258, "BackSpace": 259, "Insert": 260,
               "Right": 262, "Left": 263, "Down": 264, "Up": 265,
               "Page_Up": 266, "Page_Down": 267, "Home": 268, "End": 269,
               "Shift_L": 340, "Control_L": 341, "Alt_L": 342, "Super_L": 343,
               "Shift_R": 344, "Control_R": 345, "Alt_R": 346, "Super_R": 347,
               "Menu": 348, "Caps_Lock": 280, "Scroll_Lock": 281, "Num_Lock": 282,
               "Print": 283, "Pause": 284, "KP_Enter": 335, "KP_Add": 334,
               "KP_Subtract": 333, "KP_Multiply": 332, "KP_Divide": 331,
               "KP_Decimal": 330, "KP_Equal": 336}
    if name in special:
        return special[name]
    if name.startswith("F") and name[1:].isdigit():
        return 289 + int(name[1:])
    if name.startswith("KP_") and name[3:].isdigit():
        return 320 + int(name[3:])
    character = Gdk.keyval_to_unicode(Gdk.keyval_to_upper(event.keyval))
    return character if 32 <= character <= 96 else None


class ControlsDialog(Gtk.Dialog):
    def __init__(self, parent, library, connect_feedback=None):
        super().__init__(title=tr("Teclado e mouse"), transient_for=parent, modal=True)
        self.profile = Controls(library)
        self.connect_feedback = connect_feedback
        self.values = self.profile.load()
        self.held = set()
        self.get_style_context().add_class("input-editor")
        self.set_default_size(950, 700)
        for title, response in ((tr("Restaurar padrão"), 10), (tr("Cancelar"), Gtk.ResponseType.CANCEL),
                                (tr("Salvar perfil"), Gtk.ResponseType.OK)):
            self.add_button(title, response).get_style_context().add_class("secondary")
        self.set_default_response(Gtk.ResponseType.OK)
        self.connect("response", self.respond)
        content = self.get_content_area()
        content.set_spacing(12)
        content.set_border_width(18)
        intro = Gtk.Label(label=tr("Clique numa atribuição para remapear. Clique no desenho para testar teclas e botões do mouse."), xalign=0)
        intro.set_line_wrap(True)
        content.pack_start(intro, False, False, 0)
        self.preview = InputPreview()
        self.preview.set_can_focus(True)
        self.preview.get_accessible().set_name(tr("Teste de teclado e mouse"))
        self.preview.add_events(Gdk.EventMask.BUTTON_PRESS_MASK | Gdk.EventMask.BUTTON_RELEASE_MASK)
        self.preview.connect("button-press-event", self.preview_click, True)
        self.preview.connect("button-release-event", self.preview_click, False)
        self.connect("key-press-event", self.preview_key, True)
        self.connect("key-release-event", self.preview_key, False)
        self.connect("focus-out-event", self.clear_preview)
        content.pack_start(self.preview, False, False, 0)

        options = Gtk.Expander(label=tr("Opções de câmera pelo mouse"))
        options_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6, margin=6)
        self.mouse = Gtk.CheckButton(label=tr("Mover a câmera com o mouse"))
        self.invert_x = Gtk.CheckButton(label=tr("Inverter mouse na horizontal"))
        self.invert_y = Gtk.CheckButton(label=tr("Inverter mouse na vertical"))
        for widget in (self.mouse, self.invert_x, self.invert_y):
            options_box.pack_start(widget, False, False, 0)
        row = Gtk.Box(spacing=12)
        row.pack_start(Gtk.Label(label=tr("Sensibilidade do mouse"), xalign=0), True, True, 0)
        self.sensitivity = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, .1, 5., .1)
        self.sensitivity.set_digits(1)
        self.sensitivity.set_draw_value(True)
        self.sensitivity.set_size_request(210, -1)
        row.pack_end(self.sensitivity, False, False, 0)
        options_box.pack_start(row, False, False, 0)
        options.add(options_box)
        content.pack_start(options, False, False, 0)
        scroller = Gtk.ScrolledWindow()
        scroller.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        columns = [Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12) for _ in range(2)]
        grid = Gtk.Grid(column_spacing=12, column_homogeneous=True, margin=4)
        for index, column in enumerate(columns):
            grid.attach(column, index, 0, 1, 1)
        self.buttons = {}
        for group, (first, last), column in GROUPS:
            panel = Gtk.Grid(column_spacing=12, row_spacing=5, margin=2)
            panel.get_style_context().add_class("input-mapping-group")
            heading = Gtk.Label(label=tr(group), xalign=0)
            heading.get_style_context().add_class("input-mapping-heading")
            panel.attach(heading, 0, 0, 2, 1)
            for index, (key, title, _) in enumerate(ACTIONS[first:last], 1):
                action = Gtk.Label(label=tr(title), xalign=0, hexpand=True)
                action.set_line_wrap(True)
                panel.attach(action, 0, index, 1, 1)
                button = Gtk.Button()
                button.get_style_context().add_class("key")
                button.set_size_request(110, -1)
                button.connect("clicked", self.capture, key, tr(title))
                panel.attach(button, 1, index, 1, 1)
                self.buttons[key] = button
            columns[column].pack_start(panel, False, False, 0)
        scroller.add(grid)
        content.pack_start(scroller, True, True, 0)
        self.status = Gtk.Label(xalign=0)
        self.status.set_line_wrap(True)
        content.pack_start(self.status, False, False, 0)
        self.refresh()
        if self.connect_feedback is not None:
            self.connect_feedback(self)

    def show_input(self, code, down):
        if code is None:
            return
        if down:
            if code in self.held:
                return
            self.held.add(code)
        else:
            self.held.discard(code)
        self.refresh_preview()

    def refresh_preview(self):
        self.preview.show_input(self.held)
        for action, button in self.buttons.items():
            styling = button.get_style_context()
            if self.values[action] in self.held:
                styling.add_class("input-down")
            else:
                styling.remove_class("input-down")

    def clear_preview(self, *_):
        self.held.clear()
        self.refresh_preview()
        return False

    def preview_key(self, _, event, down):
        code = key_code(event)
        self.show_input(code, down)
        return self.preview.has_focus() and code is not None and code != 258

    def preview_click(self, area, event, down):
        if down:
            area.grab_focus()
        self.show_input(MOUSE_BINDINGS.get(event.button), down)
        return True

    def refresh(self):
        for key, button in self.buttons.items():
            button.set_label(binding_label(self.values[key]))
        self.mouse.set_active(bool(self.values["mouse_camera"]))
        self.invert_x.set_active(bool(self.values["invert_x"]))
        self.invert_y.set_active(bool(self.values["invert_y"]))
        self.sensitivity.set_value(self.values["sensitivity"])
        self.refresh_preview()

    def capture(self, _, key, title):
        popup = Gtk.Dialog(title=title, transient_for=self, modal=True)
        popup.add_button(tr("Cancelar"), Gtk.ResponseType.CANCEL)
        area = Gtk.EventBox()
        area.add_events(Gdk.EventMask.BUTTON_PRESS_MASK)
        text = Gtk.Label(label=tr("Pressione uma tecla, ou clique nesta área com o botão desejado.\n"
                        "Esc também pode ser atribuído. Delete remove a atribuição."))
        text.set_line_wrap(True)
        text.set_margin_top(24); text.set_margin_bottom(24)
        text.set_margin_start(24); text.set_margin_end(24)
        text.set_max_width_chars(48)
        area.add(text)
        popup.get_content_area().add(area)

        def assign(code):
            if not valid_binding(code):
                text.set_text(tr("Tecla não suportada ou reservada (F1 / F3 / F5 / F8 / F9 / F11). Escolha outra ou cancele."))
                return True
            previous = next((title for name, title, _ in ACTIONS
                             if name != key and code and self.values[name] == code), None)
            if previous:
                text.set_text(tr("{button} já está em ‘{action}’.\nRemova a atribuição anterior ou escolha outro botão.").format(button=binding_label(code), action=tr(previous)))
                return True
            self.values[key] = code
            self.buttons[key].set_label(binding_label(code))
            popup.response(Gtk.ResponseType.OK)
            return True

        def keyboard(_, event):
            return assign(0 if event.keyval == Gdk.KEY_Delete else key_code(event))

        def mouse(_, event):
            return assign(MOUSE_BINDINGS.get(event.button))

        popup.connect("key-press-event", keyboard)
        area.connect("button-press-event", mouse)
        if self.connect_feedback is not None:
            self.connect_feedback(popup)
        popup.show_all()
        popup.run()
        popup.destroy()

    def respond(self, _, response):
        if response == 10:
            self.values = dict(DEFAULTS)
            self.refresh()
            self.status.set_text(tr("Padrão restaurado. Clique em Salvar perfil para aplicar."))
        elif response == Gtk.ResponseType.OK:
            self.values.update(mouse_camera=int(self.mouse.get_active()),
                               invert_x=int(self.invert_x.get_active()),
                               invert_y=int(self.invert_y.get_active()),
                               sensitivity=self.sensitivity.get_value())
            try:
                self.profile.save(self.values)
            except (ValueError, OSError) as exc:
                self.status.set_text(str(exc))
                return
            self.destroy()
        else:
            self.destroy()
