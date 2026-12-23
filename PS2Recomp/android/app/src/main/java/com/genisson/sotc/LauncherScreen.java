package com.genisson.sotc;

import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Insets;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.os.Build;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.RelativeSizeSpan;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

final class LauncherScreen extends ScrollView {
    static final int BACKGROUND = 0xff161411;
    static final int GOLD = 0xffddbf83;
    static final int CREAM = 0xfff5eada;
    static final int MUTED = 0xffc1b4a0;
    private static final int MATCH = ViewGroup.LayoutParams.MATCH_PARENT;
    private static final int WRAP = ViewGroup.LayoutParams.WRAP_CONTENT;

    final Button playButton;
    final Button importButton;
    final Button playerButton;
    final Button prepareButton;
    final Button cancelButton;
    final Button controlsButton;
    final Button languageButton;
    final Button settingsButton;
    final Button texturesButton;
    final Button achievementsButton;
    final TextView status;
    final ProgressBar progress;

    private final LinearLayout page;
    private final FrameLayout hero;
    private final LinearLayout titleBlock;
    private final TextView title;
    private final LinearLayout menuColumn;
    private final LinearLayout menu;
    private final LinearLayout card;
    private final LinearLayout[] quickActions;
    private final TextView heading;
    private final TextView footer;
    private Button primaryAction;
    private int measuredWidthDp = -1;
    private int measuredHeightDp = -1;
    private float fontScale;
    private boolean pinnedHero;

    LauncherScreen(Context context) {
        super(context);
        setFillViewport(true);
        setBackgroundColor(BACKGROUND);
        setVerticalScrollBarEnabled(false);
        setOverScrollMode(OVER_SCROLL_IF_CONTENT_SCROLLS);

        page = vertical();
        addView(page, new ScrollView.LayoutParams(MATCH, WRAP));

        hero = new FrameLayout(context);
        hero.setBackground(new HeroArt(BitmapFactory.decodeResource(
                getResources(), R.drawable.launcher_landscape)));
        page.addView(hero);

        titleBlock = vertical();
        titleBlock.setGravity(Gravity.CENTER_HORIZONTAL);
        hero.addView(titleBlock, new FrameLayout.LayoutParams(MATCH, WRAP, Gravity.TOP));

        ImageView sigil = new ImageView(context);
        sigil.setImageResource(R.drawable.ic_launcher_sigil);
        sigil.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        titleBlock.addView(sigil, new LinearLayout.LayoutParams(dp(34), dp(34)));

        SpannableString wordmark = new SpannableString(getResources().getText(R.string.launcher_title));
        int subtitleStart = wordmark.toString().indexOf('\n') + 1;
        wordmark.setSpan(new RelativeSizeSpan(.53f), subtitleStart, wordmark.length(),
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        title = text(wordmark, 48, CREAM);
        title.setTypeface(Typeface.create("serif", Typeface.NORMAL));
        title.setLetterSpacing(.085f);
        title.setGravity(Gravity.CENTER);
        title.setAccessibilityHeading(true);
        title.setShadowLayer(dp(6), 0, dp(2), 0xe6000000);
        add(titleBlock, title, 8);

        menuColumn = vertical();
        menuColumn.setGravity(Gravity.CENTER);
        page.addView(menuColumn);
        menu = vertical();
        menuColumn.addView(menu);

        card = vertical();
        card.setBackground(panel(context));
        add(menu, card, 0);

        LinearLayout discHeading = new LinearLayout(context);
        discHeading.setGravity(Gravity.CENTER_VERTICAL);
        add(card, discHeading, 0);
        heading = text("", 17, GOLD);
        heading.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        heading.setAccessibilityHeading(true);
        discHeading.addView(heading, new LinearLayout.LayoutParams(0, WRAP, 1f));

        progress = new ProgressBar(context, null, android.R.attr.progressBarStyleSmall);
        progress.setIndeterminateTintList(ColorStateList.valueOf(GOLD));
        progress.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        progress.setVisibility(GONE);
        LinearLayout.LayoutParams progressParams = new LinearLayout.LayoutParams(dp(20), dp(20));
        progressParams.setMarginStart(dp(10));
        discHeading.addView(progress, progressParams);

        status = text("", 15, MUTED);
        status.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        add(card, status, 4);

        playButton = action(R.string.launcher_play, R.drawable.ic_launcher_sword);
        add(card, playButton, 14);
        importButton = action(R.string.launcher_import, R.drawable.ic_launcher_disc);
        add(card, importButton, 8);
        prepareButton = action(R.string.launcher_prepare_retry, R.drawable.ic_launcher_sigil);
        prepareButton.setVisibility(GONE);
        add(card, prepareButton, 8);
        playerButton = action(R.string.launcher_player_import, R.drawable.ic_launcher_sigil);
        add(card, playerButton, 8);
        cancelButton = action(R.string.launcher_prepare_cancel, 0);
        styleAction(cancelButton, false);
        cancelButton.setVisibility(GONE);
        add(card, cancelButton, 8);
        controlsButton = action(R.string.launcher_controls, R.drawable.ic_launcher_controls);
        styleAction(controlsButton, false);
        settingsButton = action(R.string.launcher_settings, R.drawable.ic_launcher_settings);
        styleAction(settingsButton, false);
        languageButton = action(R.string.launcher_language, R.drawable.ic_launcher_language);
        styleAction(languageButton, false);
        texturesButton = action(R.string.launcher_textures, R.drawable.ic_launcher_textures);
        styleAction(texturesButton, false);
        achievementsButton = action(R.string.achievement_title, R.drawable.ic_launcher_trophy);
        styleAction(achievementsButton, false);
        quickActions = new LinearLayout[] {
            pair(controlsButton, settingsButton), pair(texturesButton, languageButton)
        };
        for (LinearLayout row : quickActions) add(menu, row, 8);
        add(menu, achievementsButton, 8);
        setPrimaryAction(playButton);

        footer = text("", 13, MUTED);
        footer.setGravity(Gravity.CENTER);
        footer.setLineSpacing(dp(3), 1f);
        add(menu, footer, 12);

        updateLayout(getResources().getConfiguration());
        setOnApplyWindowInsetsListener((view, insets) -> {
            if (Build.VERSION.SDK_INT >= 30) {
                Insets safe = insets.getInsets(
                        WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                setPadding(safe.left, safe.top, safe.right, safe.bottom);
            }
            return insets;
        });
    }

    void applyLanguage(Context localized, boolean canPrepare) {
        heading.setText(localized.getText(BuildConfig.PORTABLE && !canPrepare
                ? R.string.launcher_player_heading : R.string.launcher_disc_heading));
        importButton.setText(localized.getText(R.string.launcher_import));
        prepareButton.setText(localized.getText(R.string.launcher_prepare_retry));
        playerButton.setText(localized.getText(R.string.launcher_player_import));
        playerButton.setVisibility(BuildConfig.PORTABLE && !canPrepare ? VISIBLE : GONE);
        cancelButton.setText(localized.getText(R.string.launcher_prepare_cancel));
        controlsButton.setText(localized.getText(R.string.launcher_controls));
        languageButton.setText(localized.getText(R.string.launcher_language));
        settingsButton.setText(localized.getText(R.string.launcher_settings));
        texturesButton.setText(localized.getText(R.string.launcher_textures));
        achievementsButton.setText(localized.getText(R.string.achievement_title));
        footer.setText(localized.getString(R.string.launcher_disc_edition) + "\n"
                + localized.getString(R.string.launcher_saves));
    }

    void updateLayout(Configuration config) {
        fontScale = config.fontScale;
        measuredWidthDp = -1;
        requestLayout();
    }

    @Override protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        float density = getResources().getDisplayMetrics().density;
        int widthDp = Math.round((MeasureSpec.getSize(widthMeasureSpec) - getPaddingLeft() - getPaddingRight()) / density);
        int heightDp = Math.round((MeasureSpec.getSize(heightMeasureSpec) - getPaddingTop() - getPaddingBottom()) / density);
        if (widthDp != measuredWidthDp || heightDp != measuredHeightDp) {
            measuredWidthDp = widthDp;
            measuredHeightDp = heightDp;
            layoutContent(widthDp, heightDp);
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec);
    }

    private void layoutContent(int widthDp, int heightDp) {
        boolean sideBySide = widthDp > heightDp && widthDp >= 640;
        page.setOrientation(sideBySide ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        page.setGravity(Gravity.TOP);
        pinnedHero = sideBySide;
        hero.setTranslationY(pinnedHero ? getScrollY() : 0);
        int menuWidth = widthDp;
        if (sideBySide) {
            // One screen tall and pinned while the menu beside it scrolls, so the
            // picture is never cut at the rider.
            hero.setMinimumHeight(0);
            hero.setLayoutParams(new LinearLayout.LayoutParams(0, dp(heightDp), 1f));
            menuWidth = Math.min(467, Math.round(widthDp * .46f));
            LinearLayout.LayoutParams column = new LinearLayout.LayoutParams(dp(menuWidth), WRAP);
            column.gravity = Gravity.CENTER_VERTICAL;
            menuColumn.setLayoutParams(column);
        } else {
            int height = Math.max(260, Math.min(450, Math.round(heightDp * .46f)));
            hero.setMinimumHeight(dp(height));
            hero.setLayoutParams(new LinearLayout.LayoutParams(MATCH, WRAP, 1f));
            menuColumn.setLayoutParams(new LinearLayout.LayoutParams(MATCH, WRAP));
        }
        int margin = menuWidth < 400 ? 16 : 22;
        int contentWidth = menuWidth - margin * 2;
        boolean capMenuWidth = !sideBySide && contentWidth > 460;
        menuColumn.setPadding(dp(margin), dp(sideBySide ? 12 : 0), dp(margin), dp(sideBySide ? 12 : 20));
        menu.setLayoutParams(new LinearLayout.LayoutParams(
                capMenuWidth ? dp(460) : MATCH, WRAP));
        card.setPadding(dp(16), dp(sideBySide ? 12 : 16), dp(16), dp(sideBySide ? 12 : 16));
        titleBlock.setPadding(dp(12), dp(sideBySide ? 22 : 26), dp(12), dp(16));
        title.setTextSize(widthDp < 340 ? 38 : sideBySide ? 45 : 50);

        int actionWidth = capMenuWidth ? 460 : contentWidth;
        boolean stackActions = actionWidth < 318 * Math.max(1f, fontScale);
        for (LinearLayout row : quickActions) {
            row.setOrientation(stackActions ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
            row.getChildAt(0).setLayoutParams(quickActionLayout(stackActions));
            LinearLayout.LayoutParams second = quickActionLayout(stackActions);
            if (stackActions) second.topMargin = dp(8);
            else second.setMarginStart(dp(8));
            row.getChildAt(1).setLayoutParams(second);
        }
    }

    @Override protected void onScrollChanged(int left, int top, int oldLeft, int oldTop) {
        super.onScrollChanged(left, top, oldLeft, oldTop);
        if (pinnedHero) hero.setTranslationY(top);
    }

    private LinearLayout pair(Button first, Button second) {
        LinearLayout row = new LinearLayout(getContext());
        for (Button button : new Button[] { first, second }) {
            // Half-width buttons: keep the longest label on one line on a small phone.
            button.setTextSize(15);
            button.setCompoundDrawablePadding(dp(8));
            button.setPaddingRelative(dp(10), dp(9), dp(8), dp(9));
            row.addView(button);
        }
        return row;
    }

    private static LinearLayout.LayoutParams quickActionLayout(boolean stacked) {
        return stacked ? new LinearLayout.LayoutParams(MATCH, WRAP)
                : new LinearLayout.LayoutParams(0, MATCH, 1f);
    }

    void setPrimaryAction(Button action) {
        if (primaryAction == action) return;
        primaryAction = action;
        styleAction(playButton, action == playButton);
        styleAction(importButton, action == importButton);
        styleAction(prepareButton, action == prepareButton);
        styleAction(playerButton, action == playerButton);
    }

    private Button action(int label, int icon) {
        return action(getContext(), getResources().getText(label), icon);
    }

    static Button action(Context context, CharSequence label, int icon) {
        Button button = new Button(context);
        button.setText(label);
        button.setAllCaps(false);
        button.setSingleLine(false);
        button.setTextSize(16);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        button.setLetterSpacing(.01f);
        button.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        button.setMinHeight(dp(context, 50));
        button.setMinimumHeight(dp(context, 50));
        button.setMinWidth(0);
        button.setMinimumWidth(0);
        button.setCompoundDrawablePadding(dp(context, 12));
        Drawable symbol = icon == 0 ? null : context.getDrawable(icon);
        if (symbol != null) symbol.setBounds(0, 0, dp(context, 24), dp(context, 24));
        button.setCompoundDrawablesRelative(symbol, null, null, null);
        button.setStateListAnimator(null);
        return button;
    }

    static void styleAction(Button button, boolean highlighted) {
        Context context = button.getContext();
        int top = highlighted ? 0xffe4c992 : 0xff302920;
        int bottom = highlighted ? 0xffc7a468 : 0xff28221c;
        int border = highlighted ? 0xffefd7a3 : 0xff68553b;
        int label = highlighted ? 0xff22190f : CREAM;
        int[][] states = { { -android.R.attr.state_enabled }, {} };
        ColorStateList labels = new ColorStateList(states, new int[] { 0xff9b8c77, label });
        StateListDrawable background = new StateListDrawable();
        background.addState(states[0], surface(context, 0xff252019, 0xff252019, 0xff4a3b2b));
        background.addState(new int[] { android.R.attr.state_focused }, surface(context, top, bottom, CREAM));
        background.addState(states[1], surface(context, top, bottom, border));
        button.setBackground(new RippleDrawable(
                ColorStateList.valueOf(highlighted ? 0x46291e13 : 0x45ddbf83), background, null));
        button.setPaddingRelative(dp(context, 14), dp(context, 9), dp(context, 14), dp(context, 9));
        button.setTextColor(labels);
        button.setCompoundDrawableTintList(labels);
    }

    /** "Name · value" with the value in gold, so the current choice stands out in a list. */
    static CharSequence optionValue(Context labels, CharSequence name, CharSequence value) {
        String line = labels.getString(R.string.game_option_value, name, value);
        SpannableString styled = new SpannableString(line);
        int start = line.lastIndexOf(value.toString());
        if (start > 0) styled.setSpan(new ForegroundColorSpan(GOLD), start, start + value.length(),
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        return styled;
    }

    static TextView label(Context context, CharSequence content, int size, int color) {
        TextView view = new TextView(context);
        view.setText(content);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    /** A gold slider whose track lines up with the text above it and has a finger-sized row. */
    static SeekBar slider(Context context) {
        SeekBar seek = new SeekBar(context);
        ColorStateList accent = ColorStateList.valueOf(GOLD);
        seek.setProgressTintList(accent);
        seek.setThumbTintList(accent);
        seek.setProgressBackgroundTintList(ColorStateList.valueOf(0xff8d7758));
        seek.setMinimumHeight(dp(context, 48));
        seek.setPadding(dp(context, 8), 0, dp(context, 8), 0);
        return seek;
    }

    static CheckBox toggle(Context context, CharSequence label) {
        CheckBox check = new CheckBox(context);
        check.setText(label);
        check.setTextSize(16);
        check.setTextColor(new ColorStateList(new int[][] { { -android.R.attr.state_enabled }, {} },
                new int[] { 0xff9b8c77, CREAM }));
        check.setButtonTintList(new ColorStateList(new int[][] { { -android.R.attr.state_enabled }, {} },
                new int[] { 0xff6b5d49, GOLD }));
        check.setMinHeight(dp(context, 48));
        check.setPaddingRelative(dp(context, 8), 0, 0, 0);
        return check;
    }

    static GradientDrawable panel(Context context) {
        return surface(context, 0xff242019, 0xff1d1a16, 0xff554633);
    }

    private static GradientDrawable surface(Context context, int top, int bottom, int stroke) {
        GradientDrawable drawable = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM, new int[] { top, bottom });
        drawable.setCornerRadius(dp(context, 10));
        drawable.setStroke(dp(context, 1), stroke);
        return drawable;
    }

    private LinearLayout vertical() {
        LinearLayout layout = new LinearLayout(getContext());
        layout.setOrientation(LinearLayout.VERTICAL);
        return layout;
    }

    private TextView text(CharSequence content, int size, int color) {
        return label(getContext(), content, size, color);
    }

    private void add(LinearLayout parent, View view, int topMargin) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(MATCH, WRAP);
        params.topMargin = dp(topMargin);
        parent.addView(view, params);
    }

    private int dp(int value) {
        return dp(getContext(), value);
    }

    static int dp(Context context, int value) {
        return Math.round(value * context.getResources().getDisplayMetrics().density);
    }

    private static final class HeroArt extends Drawable {
        private final Bitmap bitmap;
        private final RectF imageBounds = new RectF();
        private final Paint image = new Paint(Paint.FILTER_BITMAP_FLAG);
        private final Paint shade = new Paint();

        HeroArt(Bitmap bitmap) {
            this.bitmap = bitmap;
        }

        @Override protected void onBoundsChange(Rect bounds) {
            if (bounds.isEmpty()) return;
            float scale = Math.max((float) bounds.width() / bitmap.getWidth(),
                    (float) bounds.height() / bitmap.getHeight());
            float width = bitmap.getWidth() * scale;
            float height = bitmap.getHeight() * scale;
            // Keep both the colossus and the rider in the portrait crop.
            float left = bounds.left - (width - bounds.width()) * .92f;
            float top = bounds.top - (height - bounds.height()) * .52f;
            imageBounds.set(left, top, left + width, top + height);
            shade.setShader(new LinearGradient(0, bounds.top, 0, bounds.bottom,
                    new int[] { 0xdf161411, 0xb8161411, 0x14161411, 0x30161411, BACKGROUND },
                    new float[] { 0f, .31f, .54f, .78f, 1f }, Shader.TileMode.CLAMP));
        }

        @Override public void draw(Canvas canvas) {
            Rect bounds = getBounds();
            int saved = canvas.save();
            canvas.clipRect(bounds);
            canvas.drawBitmap(bitmap, null, imageBounds, image);
            canvas.drawRect(bounds, shade);
            canvas.restoreToCount(saved);
        }

        @Override public void setAlpha(int alpha) {
            image.setAlpha(alpha);
            shade.setAlpha(alpha);
            invalidateSelf();
        }

        @Override public void setColorFilter(ColorFilter colorFilter) {
            image.setColorFilter(colorFilter);
            invalidateSelf();
        }

        @Override public int getOpacity() {
            return PixelFormat.TRANSLUCENT;
        }
    }
}
