package com.genisson.sotc;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.text.DateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.Map;

final class AchievementPanel {
    private AchievementPanel() {}

    static void show(Activity activity, Context labels) {
        ScrollView scroll = new ScrollView(activity);
        LinearLayout content = new LinearLayout(activity);
        content.setOrientation(LinearLayout.VERTICAL);
        int padding = LauncherScreen.dp(activity, 20);
        content.setPadding(padding, padding / 2, padding, padding / 2);
        scroll.addView(content);
        populate(labels, content);
        new AlertDialog.Builder(activity).setTitle(labels.getText(R.string.achievement_title))
                .setView(scroll).setPositiveButton(labels.getText(R.string.game_close), null).show();
    }

    static void populate(Context labels, LinearLayout content) {
        Context context = content.getContext();
        AchievementCatalog catalog = AchievementCatalog.load(context);
        if (catalog.badges().isEmpty()) {
            addLabel(content, labels.getText(R.string.achievement_unavailable), 15, LauncherScreen.MUTED);
            return;
        }

        Locale locale = labels.getResources().getConfiguration().getLocales().get(0);
        DateFormat dates = DateFormat.getDateInstance(DateFormat.MEDIUM, locale);
        Map<String, AchievementCatalog.Text> translations = catalog.translations(context, locale);
        Map<String, Long> progress = catalog.progress(context.getFilesDir());
        TextView summary = addLabel(content, labels.getString(R.string.achievement_summary,
                progress.size(), catalog.badges().size()), 17, LauncherScreen.GOLD);
        summary.setAccessibilityHeading(true);

        for (AchievementCatalog.Badge badge : catalog.badges().values()) {
            Long unlock = progress.get(badge.id());
            LinearLayout row = new LinearLayout(context);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setBackground(LauncherScreen.panel(context));
            int padding = LauncherScreen.dp(context, 12);
            row.setPaddingRelative(padding, padding, padding, padding);
            LinearLayout.LayoutParams rowSize = new LinearLayout.LayoutParams(-1, -2);
            rowSize.topMargin = LauncherScreen.dp(context, 8);
            content.addView(row, rowSize);

            ImageView icon = new ImageView(context);
            icon.setImageDrawable(badge.artwork(context));
            icon.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            icon.setAlpha(unlock == null ? .48f : 1f);
            int iconSize = LauncherScreen.dp(context, 54);
            LinearLayout.LayoutParams iconLayout = new LinearLayout.LayoutParams(iconSize, iconSize);
            iconLayout.setMarginEnd(padding);
            row.addView(icon, iconLayout);

            LinearLayout text = new LinearLayout(context);
            text.setOrientation(LinearLayout.VERTICAL);
            row.addView(text, new LinearLayout.LayoutParams(0, -2, 1));
            AchievementCatalog.Text heading = badge.text(locale, translations);
            TextView title = addLabel(text, heading.name(), 17, LauncherScreen.CREAM);
            title.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            title.setAccessibilityHeading(true);
            addLabel(text, heading.description(), 14, LauncherScreen.MUTED);
            TextView details = addLabel(text, labels.getString(R.string.achievement_rarity_points,
                    labels.getText(badge.rarity().label), badge.points()), 13, badge.rarity().color);
            details.setPadding(0, LauncherScreen.dp(context, 4), 0, 0);
            addLabel(text, unlock == null ? labels.getString(R.string.achievement_locked)
                    : labels.getString(R.string.achievement_unlocked_on, dates.format(new Date(unlock * 1000))),
                    13, unlock == null ? LauncherScreen.MUTED : LauncherScreen.GOLD);
        }
    }

    static TextView addLabel(LinearLayout parent, CharSequence text, int size, int color) {
        TextView label = new TextView(parent.getContext());
        label.setText(text);
        label.setTextSize(size);
        label.setTextColor(color);
        parent.addView(label, new LinearLayout.LayoutParams(-1, -2));
        return label;
    }
}
