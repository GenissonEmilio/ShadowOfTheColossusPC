"""GTK collection view for achievements earned in the launcher's active profile."""

from gi.repository import GLib, Gtk

from achievement_data import PROGRESS_FILE, RARITIES, load_catalog, load_progress, unlock_date
from language import translate as tr
from model import SOURCE_ROOT, assets_directory
from widgets import Icon, Medal, box, label, style


class AchievementCard(Gtk.Box):
    def __init__(self, achievement, directory, language):
        super().__init__(orientation=Gtk.Orientation.HORIZONTAL, spacing=14)
        style(self, "achievement-row")
        self.language = language
        try:
            self.icon = Medal(directory / achievement.icon, 70)
        except GLib.Error:
            self.icon = Icon("trophy", 40)
        self.pack_start(self.icon, False, False, 0)

        name, description = achievement.text(language)
        info = box(spacing=2)
        info.set_valign(Gtk.Align.CENTER)
        for text, name in ((name, "achievement-name"), (description, "muted")):
            line = label(text, name, wrap=True)
            line.set_width_chars(20)
            line.set_max_width_chars(34)
            info.pack_start(line, False, False, 0)
        details = box(Gtk.Orientation.HORIZONTAL, spacing=9)
        rarity = label(tr(RARITIES[achievement.rarity]), "small", f"rarity-{achievement.rarity}")
        rarity.set_tooltip_text(tr("Raridade estimada pela dificuldade"))
        details.pack_start(rarity, False, False, 0)
        self.status = label("", "small", "muted")
        details.pack_start(self.status, False, False, 0)
        info.pack_start(details, False, False, 3)
        self.pack_start(info, True, True, 0)

    def set_progress(self, timestamp):
        unlocked = timestamp is not None
        context = self.get_style_context()
        (context.add_class if unlocked else context.remove_class)("achievement-unlocked")
        if isinstance(self.icon, Medal):
            self.icon.set_unlocked(unlocked)
        date = unlock_date(timestamp, self.language) if unlocked else ""
        self.status.set_text(date or tr("Desbloqueada" if unlocked else "Bloqueada"))


class AchievementsPage(Gtk.Box):
    def __init__(self, library, language):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=14)
        self.language = language
        self.progress_path = library.player_directory / PROGRESS_FILE
        bundle = assets_directory() / "achievements"
        self.directory = bundle if bundle.is_dir() else SOURCE_ROOT / "game/achievements"
        self.rows = {}
        self.catalog = ()
        self.progress = {}
        self.filter = "all"

        heading = box(Gtk.Orientation.HORIZONTAL, spacing=30)
        self.pack_start(heading, False, False, 0)
        self.summary = box(spacing=6)
        self.summary.set_size_request(420, -1)
        self.summary.pack_start(label(tr("Conquistas"), "section-title"), False, False, 0)
        metrics = box(Gtk.Orientation.HORIZONTAL, spacing=12)
        self.count = label("", "muted")
        metrics.pack_start(self.count, True, True, 0)
        self.percent = label("", "accent")
        metrics.pack_end(self.percent, False, False, 0)
        self.summary.pack_start(metrics, False, False, 0)
        self.bar = Gtk.ProgressBar()
        self.bar.get_accessible().set_name(tr("Progresso deste perfil"))
        self.bar.set_tooltip_text(tr("Progresso deste perfil"))
        self.summary.pack_start(self.bar, False, False, 0)
        heading.pack_start(self.summary, False, False, 0)

        self.filters = box(Gtk.Orientation.HORIZONTAL, spacing=4, classes=("segments",))
        self.filters.set_valign(Gtk.Align.END)
        group = None
        for key, text in (("all", "Todas"), ("unlocked", "Desbloqueadas"), ("locked", "Bloqueadas")):
            button = style(Gtk.RadioButton.new_with_label_from_widget(group, tr(text)), "segment")
            button.set_mode(False)
            button.connect("toggled", self.on_filter, key)
            self.filters.pack_start(button, False, False, 0)
            group = button
        heading.pack_end(self.filters, False, False, 0)

        self.notice = label("", "notice", wrap=True)
        self.notice.set_no_show_all(True)
        self.pack_start(self.notice, False, False, 0)

        self.collection = Gtk.FlowBox(homogeneous=True, selection_mode=Gtk.SelectionMode.NONE,
                                      min_children_per_line=1, max_children_per_line=3,
                                      column_spacing=12, row_spacing=12)
        self.collection.set_sort_func(self.compare)
        self.collection.set_filter_func(self.matches)
        self.pack_start(self.collection, False, False, 0)
        self.empty = label("", "notice", wrap=True)
        self.empty.set_no_show_all(True)
        self.pack_start(self.empty, False, False, 0)

    def refresh(self):
        if not self.rows:
            try:
                self.catalog = load_catalog(self.directory)
            except (OSError, ValueError) as error:
                self.notice.set_text(tr("Não foi possível carregar o catálogo de conquistas."))
                self.notice.set_tooltip_text(str(error))
                self.notice.show()
                return
            for achievement in self.catalog:
                card = AchievementCard(achievement, self.directory, self.language)
                child = Gtk.FlowBoxChild(can_focus=False)
                child.achievement = achievement.id
                child.add(card)
                child.show_all()
                self.collection.add(child)
                self.rows[achievement.id] = card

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

        for key, card in self.rows.items():
            card.set_progress(self.progress.get(key))
        self.collection.invalidate_sort()
        self.apply_filter()

    def compare(self, first, second):
        """List the latest unlocks first, then the locked ones in campaign order."""
        order = [achievement.id for achievement in self.catalog]
        keys = [(child.achievement not in self.progress, -self.progress.get(child.achievement, 0),
                 order.index(child.achievement)) for child in (first, second)]
        return (keys[0] > keys[1]) - (keys[0] < keys[1])

    def matches(self, child):
        return self.filter == "all" or (child.achievement in self.progress) == (self.filter == "unlocked")

    def on_filter(self, button, key):
        if button.get_active():
            self.filter = key
            self.apply_filter()

    def apply_filter(self):
        self.collection.invalidate_filter()
        visible = {"all": len(self.rows), "unlocked": len(self.progress),
                   "locked": len(self.rows) - len(self.progress)}[self.filter]
        if self.filter == "unlocked":
            self.empty.set_text(tr("Nenhuma conquista desbloqueada ainda."))
        elif self.filter == "locked":
            self.empty.set_text(tr("Você desbloqueou todas as conquistas."))
        self.empty.set_visible(bool(self.rows) and not visible)
