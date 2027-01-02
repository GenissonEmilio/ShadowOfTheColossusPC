"""Drawn widgets and small containers used by the launcher pages."""
import math

import cairo
from gi.repository import Gdk, GdkPixbuf, Gtk

from model import assets_directory


def style(widget, *names):
    context = widget.get_style_context()
    for name in names:
        context.add_class(name)
    return widget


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


class Icon(Gtk.DrawingArea):
    """Paint an icon's alpha with the text colour that the style gives it."""

    _surfaces = {}

    def __init__(self, name, size=18):
        super().__init__()
        self.size = size
        self.set_size_request(size, size)
        self.set_valign(Gtk.Align.CENTER)
        self.set_icon(name)
        self.connect("draw", self.draw)

    def set_icon(self, name):
        self.icon = name
        if name not in self._surfaces:
            self._surfaces[name] = cairo.ImageSurface.create_from_png(
                str(assets_directory() / "icons" / f"{name}.png"))
        self.queue_draw()

    def draw(self, _widget, cr):
        surface = self._surfaces[self.icon]
        scale = self.size / surface.get_width()
        cr.translate((self.get_allocated_width() - self.size) / 2,
                     (self.get_allocated_height() - self.size) / 2)
        cr.scale(scale, scale)
        context = self.get_style_context()
        Gdk.cairo_set_source_rgba(cr, context.get_color(context.get_state()))
        cr.mask_surface(surface, 0, 0)
        return False


class Medal(Gtk.DrawingArea):
    """An achievement badge cut to its round frame, dimmed while locked."""

    # The frame stops short of the edges of the square artwork.
    ZOOM = 1.19

    def __init__(self, path, size):
        super().__init__()
        self.size = size
        self.unlocked = False
        self.set_size_request(size, size)
        self.set_halign(Gtk.Align.CENTER)
        self.set_valign(Gtk.Align.CENTER)
        self.color = GdkPixbuf.Pixbuf.new_from_file(str(path))
        self.grayscale = self.color.copy()
        self.color.saturate_and_pixelate(self.grayscale, 0, False)
        self.connect("draw", self.draw)

    def set_unlocked(self, unlocked):
        self.unlocked = unlocked
        self.queue_draw()

    def draw(self, _widget, cr):
        size = self.size
        cr.translate((self.get_allocated_width() - size) / 2, (self.get_allocated_height() - size) / 2)
        cr.arc(size / 2, size / 2, size / 2, 0, 2 * math.pi)
        cr.clip()
        cr.set_source_rgb(.05, .06, .05)
        cr.paint()
        picture = self.color if self.unlocked else self.grayscale
        scale = size * self.ZOOM / picture.get_width()
        cr.translate(size * (1 - self.ZOOM) / 2, size * (1 - self.ZOOM) / 2)
        cr.scale(scale, scale)
        Gdk.cairo_set_source_pixbuf(cr, picture, 0, 0)
        cr.paint_with_alpha(1 if self.unlocked else .4)
        return False


class Artwork(Gtk.DrawingArea):
    """The launcher emblem, or the banner cropped to the space it receives."""

    _images = {}

    def __init__(self, small=False):
        super().__init__()
        self.small = small
        if small:
            self.set_size_request(36, 36)
        name = "icon.png" if small else "hero.png"
        if name not in self._images:
            self._images[name] = GdkPixbuf.Pixbuf.new_from_file(str(assets_directory() / name))
        self.picture = self._images[name]
        self.connect("draw", self.draw)

    def draw(self, _, cr):
        w, h = self.get_allocated_width(), self.get_allocated_height()
        iw, ih = self.picture.get_width(), self.picture.get_height()
        scale = min(w / iw, h / ih) if self.small else max(w / iw, h / ih)
        cr.save()
        # Wander, on the right, stays in view in every crop.
        cr.translate((w - iw * scale) * (.5 if self.small else .74),
                     (h - ih * scale) * (.5 if self.small else .09))
        cr.scale(scale, scale)
        Gdk.cairo_set_source_pixbuf(cr, self.picture, 0, 0)
        cr.paint()
        cr.restore()
        if not self.small:
            shade = cairo.LinearGradient(0, h * .74, 0, h)
            shade.add_color_stop_rgba(0, .071, .082, .071, 0)
            shade.add_color_stop_rgba(1, .071, .082, .071, .92)
            cr.set_source(shade)
            cr.paint()
        return False


class Clamp(Gtk.Box):
    """Keep a page readable on wide screens by limiting its width."""

    def __init__(self, child, maximum, *classes):
        super().__init__(orientation=Gtk.Orientation.VERTICAL)
        style(self, *classes)
        self.maximum = maximum
        self.pack_start(child, True, True, 0)

    def do_size_allocate(self, allocation):
        allocation.width = min(allocation.width, max(self.maximum, self.get_preferred_width()[0]))
        Gtk.Box.do_size_allocate(self, allocation)

    def do_get_preferred_height_for_width(self, width):
        return Gtk.Box.do_get_preferred_height_for_width(self, min(width, max(self.maximum, self.get_preferred_width()[0])))


class Scroll(Gtk.ScrolledWindow):
    """Scroll only what does not fit, at the height its contents need when wrapped."""

    def __init__(self, minimum):
        super().__init__()
        self.minimum = minimum

    def do_get_request_mode(self):
        return Gtk.SizeRequestMode.HEIGHT_FOR_WIDTH

    def do_get_preferred_height_for_width(self, width):
        return self.minimum, max(self.minimum, self.get_child().get_preferred_height_for_width(width)[1])


class Fit(Gtk.Box):
    """A row that leaves out its last items when they do not fit."""

    def __init__(self, spacing):
        super().__init__(orientation=Gtk.Orientation.HORIZONTAL, spacing=spacing)

    def shown(self):
        return [child for child in self.get_children() if child.get_visible()]

    def do_get_preferred_width(self):
        widths = [child.get_preferred_width() for child in self.shown()]
        if not widths:
            return 0, 0
        return widths[0][0], sum(natural for _, natural in widths) + self.get_spacing() * (len(widths) - 1)

    def do_get_preferred_width_for_height(self, _height):
        return self.do_get_preferred_width()

    def do_size_allocate(self, allocation):
        self.set_allocation(allocation)
        x, end = allocation.x, allocation.x + allocation.width
        for index, child in enumerate(self.shown()):
            width = child.get_preferred_width()[1]
            fits = index == 0 or x + width <= end
            child.set_child_visible(fits)
            if not fits:
                end = x
                continue
            place = Gdk.Rectangle()
            place.x, place.y, place.width, place.height = x, allocation.y, min(width, end - x), allocation.height
            child.size_allocate(place)
            x += width + self.get_spacing()

    def do_draw(self, cr):
        # Gtk.Box would paint its own background, which it only sizes in its
        # own allocation.
        for child in self.shown():
            self.propagate_draw(child, cr)
        return False


class Hints(Fit):
    """Show "Key action · Key action" text with the keys as key caps."""

    def __init__(self):
        super().__init__(spacing=18)
        self.text = ""

    def get_text(self):
        return self.text

    def set_text(self, text):
        if text == self.text:
            return
        self.text = text
        for child in self.get_children():
            child.destroy()
        for hint in text.split(" · "):
            key, _, action = hint.partition(" ")
            item = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=7)
            item.pack_start(label(key, "key-cap"), False, False, 0)
            item.pack_start(label(action, "input-hint"), False, False, 0)
            self.pack_start(item, False, False, 0)
        self.show_all()
