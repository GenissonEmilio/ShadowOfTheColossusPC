"""GTK collection view for achievements earned in the launcher's active profile."""

from gi.repository import GdkPixbuf, GLib, Gtk, Pango

from achievement_data import PROGRESS_FILE, RARITIES, load_catalog, load_progress, unlock_date
from language import translate as tr
from model import SOURCE_ROOT, assets_directory


def style(widget, *names):
    context = widget.get_style_context()
    for name in names:
        context.add_class(name)
    return widget


def label(text, *names, wrap=False):
    widget = style(Gtk.Label(label=text, xalign=0), *names)
    if wrap:
        widget.set_line_wrap(True)
        widget.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR)
        widget.set_max_width_chars(44)
    return widget


class AchievementRow(Gtk.Box):
    def __init__(self, achievement, directory, language):
        super().__init__(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        style(self, "achievement-row")
        self.language = language
        self.icon = style(Gtk.Image(), "achievement-icon")
        self.icon.set_size_request(50, 50)
        self.icon.set_valign(Gtk.Align.CENTER)
        self.pack_start(self.icon, False, False, 0)
        try:
            self.color = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(directory / achievement.icon), 48, 48, True)
        except GLib.Error:
            self.color = self.grayscale = None
        else:
            self.grayscale = self.color.copy()
            self.color.saturate_and_pixelate(self.grayscale, 0.08, False)

        name, description = achievement.text(language)
        info = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4, valign=Gtk.Align.CENTER)
        info.pack_start(label(name, "achievement-name", wrap=True), False, False, 0)
        info.pack_start(label(description, "achievement-description", wrap=True), False, False, 0)
        self.pack_start(info, True, True, 0)

        details = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4, valign=Gtk.Align.CENTER)
        rarity = style(Gtk.Label(label=tr(RARITIES[achievement.rarity]), halign=Gtk.Align.END),
                       "achievement-rarity", f"rarity-{achievement.rarity}")
        rarity.set_tooltip_text(tr("Raridade estimada pela dificuldade"))
        details.pack_start(rarity, False, False, 0)
        self.status = style(Gtk.Label(halign=Gtk.Align.END), "achievement-status")
        details.pack_start(self.status, False, False, 0)
        self.date = style(Gtk.Label(halign=Gtk.Align.END), "achievement-date")
        self.date.set_no_show_all(True)
        details.pack_start(self.date, False, False, 0)
        self.pack_end(details, False, False, 0)

    def set_progress(self, timestamp):
        unlocked = timestamp is not None
        context = self.get_style_context()
        (context.add_class if unlocked else context.remove_class)("achievement-unlocked")
        if self.color is not None:
            self.icon.set_from_pixbuf(self.color if unlocked else self.grayscale)
        else:
            fallback = "emblem-ok-symbolic" if unlocked else "changes-prevent-symbolic"
            self.icon.set_from_icon_name(fallback, Gtk.IconSize.DND)
        self.icon.set_opacity(1 if unlocked else .73)
        date = unlock_date(timestamp, self.language) if unlocked else ""
        self.status.set_text(tr("Desbloqueada" if unlocked else "Bloqueada"))
        self.date.set_text(date)
        self.date.set_visible(bool(date))


class AchievementsPage(Gtk.Box):
    def __init__(self, library, language):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        style(self, "achievements-page")
        self.set_size_request(510, -1)
        self.language = language
        self.progress_path = library.player_directory / PROGRESS_FILE
        bundle = assets_directory() / "achievements"
        self.directory = bundle if bundle.is_dir() else SOURCE_ROOT / "game/achievements"
        self.rows = {}
        self.progress = {}
        self.filter = "all"

        summary = style(Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=11), "achievement-summary")
        summary.pack_start(label(tr("Conquistas"), "achievement-title"), False, False, 0)
        self.pack_start(summary, False, False, 0)

        self.summary = style(Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6), "achievement-overview")
        metrics = Gtk.Box(spacing=12)
        self.count = label("", "achievement-count")
        self.count.set_valign(Gtk.Align.CENTER)
        metrics.pack_start(self.count, True, True, 0)
        self.percent = style(Gtk.Label(halign=Gtk.Align.END), "achievement-percent")
        metrics.pack_end(self.percent, False, False, 0)
        self.summary.pack_start(metrics, False, False, 0)
        self.bar = style(Gtk.ProgressBar(), "achievement-progress")
        self.bar.get_accessible().set_name(tr("Progresso deste perfil"))
        self.summary.pack_start(self.bar, False, False, 0)
        self.summary.pack_start(label(tr("Progresso deste perfil"), "achievement-local"), False, False, 0)
        self.summary.show_all()
        self.summary.set_no_show_all(True)
        self.summary.hide()
        summary.pack_start(self.summary, False, False, 0)

        self.filters = style(Gtk.Box(spacing=6), "achievement-filters")
        self.filters.set_no_show_all(True)
        group = None
        for key, text in (("all", "Todas"), ("unlocked", "Desbloqueadas"), ("locked", "Bloqueadas")):
            button = style(Gtk.RadioButton.new_with_label_from_widget(group, tr(text)), "achievement-filter")
            button.set_mode(False)
            button.connect("toggled", self.on_filter, key)
            button.show_all()
            self.filters.pack_start(button, False, False, 0)
            group = button
        self.pack_start(self.filters, False, False, 0)

        self.notice = label("", "achievement-notice", wrap=True)
        self.notice.set_no_show_all(True)
        self.pack_start(self.notice, False, False, 0)

        self.collection = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=7)
        self.pack_start(self.collection, False, False, 0)
        self.empty = label("", "achievement-notice", wrap=True)
        self.empty.set_no_show_all(True)
        self.pack_start(self.empty, False, False, 0)

    def refresh(self):
        if not self.rows:
            try:
                catalog = load_catalog(self.directory)
            except (OSError, ValueError) as error:
                self.notice.set_text(tr("Não foi possível carregar o catálogo de conquistas."))
                self.notice.set_tooltip_text(str(error))
                self.notice.show()
                return
            for achievement in catalog:
                row = AchievementRow(achievement, self.directory, self.language)
                self.collection.pack_start(row, False, False, 0)
                row.show_all()
                self.rows[achievement.id] = row
            self.summary.show()
            self.filters.show()

        try:
            self.progress = load_progress(self.progress_path, set(self.rows))
        except OSError as error:
            self.notice.set_text(tr("Não foi possível ler o progresso deste perfil."))
            self.notice.set_tooltip_text(str(error))
            self.notice.show()
        else:
            self.notice.hide()

        unlocked, total = len(self.progress), len(self.rows)
        self.count.set_text(tr("{unlocked} de {total} desbloqueadas").format(unlocked=unlocked, total=total))
        self.percent.set_text(f"{unlocked * 100 // total}%")
        self.bar.set_fraction(unlocked / total)

        order = sorted(self.rows, key=lambda key: (key not in self.progress, -self.progress.get(key, 0)))
        for position, key in enumerate(order):
            row = self.rows[key]
            row.set_progress(self.progress.get(key))
            self.collection.reorder_child(row, position)
        self.apply_filter()

    def on_filter(self, button, key):
        if button.get_active():
            self.filter = key
            self.apply_filter()

    def apply_filter(self):
        visible = 0
        for key, row in self.rows.items():
            unlocked = key in self.progress
            show = self.filter == "all" or unlocked == (self.filter == "unlocked")
            row.set_visible(show)
            visible += show
        if self.filter == "unlocked":
            self.empty.set_text(tr("Nenhuma conquista desbloqueada ainda."))
        elif self.filter == "locked":
            self.empty.set_text(tr("Você desbloqueou todas as conquistas."))
        self.empty.set_visible(bool(self.rows) and not visible)
