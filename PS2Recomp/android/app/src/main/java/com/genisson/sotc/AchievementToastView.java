package com.genisson.sotc;

import android.content.Context;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.Locale;

final class AchievementToastView extends LinearLayout {
    private final AchievementCatalog catalog;
    private final ImageView icon;
    private final TextView notice;
    private final TextView name;
    private String displayed;
    private Locale locale;

    AchievementToastView(Context context, AchievementCatalog catalog) {
        super(context);
        this.catalog = catalog;
        int padding = LauncherScreen.dp(context, 10);
        setGravity(Gravity.CENTER_VERTICAL);
        setPaddingRelative(padding, padding, padding * 2, padding);
        setBackground(LauncherScreen.panel(context));
        setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_YES);
        setVisibility(GONE);

        icon = new ImageView(context);
        icon.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        int iconSize = LauncherScreen.dp(context, 46);
        LayoutParams iconLayout = new LayoutParams(iconSize, iconSize);
        iconLayout.setMarginEnd(padding);
        addView(icon, iconLayout);

        LinearLayout text = new LinearLayout(context);
        text.setOrientation(VERTICAL);
        text.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        addView(text, new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT));
        notice = AchievementPanel.addLabel(text, "", 13, LauncherScreen.GOLD);
        name = AchievementPanel.addLabel(text, "", 17, LauncherScreen.CREAM);
        name.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
    }

    void display(String id, Context labels) {
        AchievementCatalog.Badge badge = id == null ? null : catalog.badges().get(id);
        if (badge == null) {
            displayed = null;
            setVisibility(GONE);
            return;
        }
        Locale current = labels.getResources().getConfiguration().getLocales().get(0);
        if (id.equals(displayed) && current.equals(locale)) return;
        if (!id.equals(displayed)) icon.setImageDrawable(badge.artwork(getContext()));
        displayed = id;
        locale = current;
        String title = badge.text(locale, catalog.translations(getContext(), locale)).name();
        CharSequence heading = labels.getText(R.string.achievement_unlocked_notice);
        notice.setText(heading);
        notice.setTextColor(badge.rarity().color);
        name.setText(title);
        setVisibility(VISIBLE);
        setContentDescription(heading + "\n" + title);
    }
}
