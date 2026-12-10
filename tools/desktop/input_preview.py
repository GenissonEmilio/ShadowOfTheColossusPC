"""Draw the keyboard and mouse input monitored by the GTK controls editor."""
from gi.repository import Gtk


def letter_row(names):
    return [(ord(name), name, 1) for name in names]


KEY_ROWS = (
    [(256, "Esc", 1)] + [(289 + n, f"F{n}", 1) for n in range(1, 13)],
    letter_row("1234567890-=") + [(259, "Bksp", 2)],
    [(258, "Tab", 1.4)] + letter_row("QWERTYUIOP[]") + [(92, "\\", 1.6)],
    [(280, "Caps", 1.6)] + letter_row("ASDFGHJKL;'") + [(257, "Enter", 2.4)],
    [(340, "Shift", 2)] + letter_row("ZXCVBNM,./") + [(344, "Shift", 3)],
    [(341, "Ctrl", 1.5), (343, "Super", 1.3), (342, "Alt", 1.2),
     (32, "Space", 6), (346, "Alt", 1.2), (347, "Super", 1.3), (345, "Ctrl", 1.5)],
)


class InputPreview(Gtk.DrawingArea):
    def __init__(self):
        super().__init__()
        self.set_size_request(410, 170)
        self.set_hexpand(True)
        self.held = set()
        self.connect("draw", self.draw_panel)

    def show_input(self, held):
        if held != self.held:
            self.held = held.copy()
            self.queue_draw()

    @staticmethod
    def block(cr, x, y, w, h, fill, outline, radius):
        cr.new_sub_path()
        cr.move_to(x + radius, y)
        cr.arc(x + w - radius, y + radius, radius, -1.5708, 0)
        cr.arc(x + w - radius, y + h - radius, radius, 0, 1.5708)
        cr.arc(x + radius, y + h - radius, radius, 1.5708, 3.1416)
        cr.arc(x + radius, y + radius, radius, 3.1416, 4.7124)
        cr.close_path()
        cr.set_source_rgb(*fill)
        cr.fill_preserve()
        cr.set_source_rgb(*outline)
        cr.stroke()

    def key(self, cr, code, name, x, y, w, h, radius=4):
        pressed = code in self.held
        fill = (.30, .70, .47) if pressed else (.15, .17, .17)
        border = (.48, .84, .61) if pressed else (.31, .35, .34)
        self.block(cr, x, y, w, h, fill, border, radius)
        cr.set_source_rgb(*((.03, .11, .07) if pressed else (.87, .88, .81)))
        extent = cr.text_extents(name)
        cr.move_to(x + (w - extent.width) / 2 - extent.x_bearing,
                   y + (h - extent.height) / 2 - extent.y_bearing)
        cr.show_text(name)

    def draw_panel(self, _, cr):
        w, h = self.get_allocated_width(), self.get_allocated_height()
        scale = min(w / 728, h / 172)
        cr.translate((w - 728 * scale) / 2, (h - 172 * scale) / 2)
        cr.scale(scale, scale)
        cr.set_line_width(1)
        cr.select_font_face("DejaVu Sans")
        cr.set_font_size(10)
        body = (.085, .097, .091)
        frame = (.31, .31, .25)
        self.block(cr, 3, 3, 603, 166, body, frame, 11)
        for index, row in enumerate(KEY_ROWS):
            x, y = 15, 13 + index * 25
            for code, name, units in row:
                self.key(cr, code, name, x, y, units * 33 - 3, 21)
                x += units * 33
        for code, name, x, y in ((265, "^", 557, 112), (263, "<", 527, 138),
                                 (264, "v", 557, 138), (262, ">", 573, 138)):
            self.key(cr, code, name, x, y, 13 if code != 263 else 25, 19)

        self.block(cr, 624, 5, 99, 162, body, frame, 38)
        self.key(cr, -1, "1", 631, 19, 39, 61, 12)
        self.key(cr, -2, "2", 677, 19, 39, 61, 12)
        self.key(cr, -3, "", 667, 33, 13, 28, 6)
        self.key(cr, -4, "4", 632, 89, 19, 24, 6)
        self.key(cr, -5, "5", 632, 117, 19, 24, 6)
        return False
