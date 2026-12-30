package com.genisson.sotc;

import static com.genisson.sotc.GameOptions.Option.*;
import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.os.Build;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.IntConsumer;
import java.util.function.IntSupplier;

final class LauncherGraphicsSettings {
    private final Activity activity;
    private final Context labels;
    private final ArrayDeque<Page> pages = new ArrayDeque<>();
    private Dialog dialog;
    private FrameLayout body;
    private TextView heading;
    private LinearLayout rows;
    private float[] requested;

    private record Page(int title, ScrollView scroll, List<Runnable> refresh) {}

    LauncherGraphicsSettings(Activity activity, Context labels) {
        this.activity = activity;
        this.labels = labels;
    }

    void showSettings() {
        requested = GameOptions.requested(activity);
        dialog = new Dialog(activity, R.style.SotcTheme);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout root = vertical();
        root.setBackgroundColor(LauncherScreen.BACKGROUND);
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            if (Build.VERSION.SDK_INT >= 30) {
                Insets safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
            }
            return insets;
        });

        WidthLayout header = new WidthLayout();
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(20), dp(12), dp(20), dp(12));
        root.addView(header, new LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT));

        Button back = LauncherScreen.action(activity, text(R.string.game_menu_back), R.drawable.ic_launcher_back);
        select(back, false);
        back.setContentDescription(text(R.string.game_menu_back));
        back.setOnClickListener(view -> goBack());
        header.addView(back, new LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT));

        heading = label("", 25, LauncherScreen.CREAM);
        heading.setGravity(Gravity.CENTER);
        heading.setTypeface(Typeface.create("serif", Typeface.NORMAL));
        heading.setAccessibilityHeading(true);
        heading.setPadding(dp(10), 0, dp(10), 0);
        header.addView(heading, new LinearLayout.LayoutParams(0, WRAP_CONTENT, 1));

        ImageView sigil = new ImageView(activity);
        sigil.setImageResource(R.drawable.ic_launcher_sigil);
        sigil.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        header.addView(sigil, new LinearLayout.LayoutParams(dp(40), dp(40)));
        header.onWidthChanged = width -> {
            boolean compact = width < widthForText(300);
            back.setText(compact ? "" : text(R.string.game_menu_back));
            back.setCompoundDrawablePadding(compact ? 0 : dp(6));
            sigil.setVisibility(compact ? View.GONE : View.VISIBLE);
        };

        View divider = new View(activity);
        divider.setBackgroundColor(0xff554633);
        root.addView(divider, new LinearLayout.LayoutParams(MATCH_PARENT, dp(1)));

        body = new FrameLayout(activity);
        root.addView(body, new LinearLayout.LayoutParams(MATCH_PARENT, 0, 1));
        dialog.setContentView(root);
        dialog.setOnKeyListener((window, key, event) -> {
            if (key != KeyEvent.KEYCODE_BACK) return false;
            if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled()) goBack();
            return true;
        });
        if (Build.VERSION.SDK_INT >= 33) {
            dialog.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::goBack);
        }
        Window window = dialog.getWindow();
        window.setBackgroundDrawable(new ColorDrawable(LauncherScreen.BACKGROUND));
        if (Build.VERSION.SDK_INT >= 30) window.setDecorFitsSystemWindows(false);
        dialog.show();
        window.setLayout(MATCH_PARENT, MATCH_PARENT);
        pushPage(R.string.launcher_settings, this::buildGraphics);
    }

    private void pushPage(int title, Runnable build) {
        ScrollView scroll = new ScrollView(activity);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        FrameLayout frame = new FrameLayout(activity);
        frame.setPadding(dp(20), dp(16), dp(20), dp(24));
        scroll.addView(frame, new ScrollView.LayoutParams(MATCH_PARENT, WRAP_CONTENT));
        rows = new LinearLayout(activity) {
            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                int width = Math.min(MeasureSpec.getSize(widthSpec), dp(940));
                super.onMeasure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), heightSpec);
            }
        };
        rows.setOrientation(LinearLayout.VERTICAL);
        frame.addView(rows, new FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.CENTER_HORIZONTAL));
        Page page = new Page(title, scroll, new ArrayList<>());
        pages.addLast(page);
        build.run();
        page.refresh().forEach(Runnable::run);
        displayPage(page);
    }

    private void displayPage(Page page) {
        body.removeAllViews();
        body.addView(page.scroll(), new FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT));
        heading.setText(text(page.title()));
    }

    private void goBack() {
        if (pages.size() <= 1) {
            dialog.dismiss();
            return;
        }
        pages.removeLast();
        displayPage(pages.getLast());
    }

    private void buildGraphics() {
        LinearLayout page = rows;
        rows = panel();
        add(page, rows, 0);
        note(R.string.launcher_graphics, true);
        if (BuildConfig.EXPERIMENTAL_VULKAN) {
            rendererChoices();
            TextView rendererNote = note(R.string.launcher_renderer_next_start, false);
            refresh(() -> rendererNote.setText(text(rendererNoteResource())));
        } else {
            note(R.string.game_renderer_gles_status, false);
        }

        WidthLayout groups = new WidthLayout();
        add(page, groups, 14);

        rows = panel();
        LinearLayout quality = rows;
        groups.addView(quality);
        note(R.string.game_quality, true);
        String[] profiles = strings(R.array.game_profiles);
        optionChoice(R.string.game_preset, PRESET, Arrays.copyOf(profiles, profiles.length - 1));
        resolution();
        optionToggle(R.string.game_fxaa, ANTI_ALIASING);
        optionChoice(R.string.game_texture_filter, TEXTURE_FILTER, strings(R.array.game_filters));
        optionChoice(R.string.game_model_detail, MODEL_DETAIL, strings(R.array.game_model_levels));
        optionChoice(R.string.game_effect_detail, EFFECT_DETAIL, strings(R.array.game_effect_levels));
        Button effects = row(text(R.string.game_effects), false);
        effects.setOnClickListener(view -> pushPage(R.string.game_effects, this::buildEffects));

        rows = panel();
        LinearLayout audioVideo = rows;
        groups.addView(audioVideo);
        groups.onWidthChanged = width -> {
            boolean wide = width >= widthForText(660);
            groups.setOrientation(wide ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
            quality.setLayoutParams(groupLayout(wide, false));
            audioVideo.setLayoutParams(groupLayout(wide, true));
        };
        note(R.string.game_av, true);
        optionToggle(R.string.game_vsync, VSYNC);
        optionToggle(R.string.game_cap30, CAP_30);
        optionToggle(R.string.game_fsr, UPSCALE_FSR);
        withDefault(R.string.game_frame_generation, strings(R.array.game_frame_generation_levels), () -> {
            float value = requested[FRAME_GENERATION.ordinal()];
            return Float.isFinite(value) ? 1 + GameOptions.generationLevel(value) : 0;
        }, index -> store(FRAME_GENERATION, index == 0 ? Float.NaN : GameOptions.generationValue(index - 1)));
        note(R.string.game_frame_generation_help, false);
        // The game shows the counter until it is turned off, so there is no separate default to offer.
        choice(R.string.game_show_fps, new String[] {text(R.string.launcher_graphics_off), text(R.string.launcher_graphics_on)},
                () -> requested[SHOW_FPS.ordinal()] == 0 ? 0 : 1, index -> store(SHOW_FPS, index));
        choice(R.string.game_fps_position, strings(R.array.game_fps_positions),
                () -> GameOptions.fpsPosition(activity).ordinal(), index -> {
                    GameOptions.storeFpsPosition(activity, FpsPosition.values()[index]);
                    refreshVisiblePages();
                });
        String[] volumeLevels = new String[11];
        for (int i = 0; i < volumeLevels.length; ++i) volumeLevels[i] = text(R.string.game_percent, i * 10);
        optionChoice(R.string.game_volume, VOLUME, volumeLevels);
        rows = page;
        note(R.string.launcher_graphics_capabilities, false);
    }

    private void rendererChoices() {
        note(R.string.game_renderer, false);
        WidthLayout options = new WidthLayout();
        add(rows, options, 8);
        String[] names = strings(R.array.game_renderers);
        for (int i = 0; i < names.length; ++i) {
            int renderer = i;
            Button button = action(names[i], false);
            button.setGravity(Gravity.CENTER);
            button.setTextSize(15);
            button.setLetterSpacing(0f);
            options.addView(button);
            refresh(() -> {
                select(button, renderer == GraphicsRenderer.requested(activity));
                button.setPaddingRelative(dp(6), dp(9), dp(6), dp(9));
            });
            button.setOnClickListener(view -> {
                GraphicsRenderer.request(activity, renderer);
                refreshVisiblePages();
            });
        }
        options.onWidthChanged = width -> {
            boolean wide = width >= widthForText(288);
            options.setOrientation(wide ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
            for (int i = 0; i < options.getChildCount(); i++) {
                LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                        wide ? 0 : MATCH_PARENT, wide ? MATCH_PARENT : WRAP_CONTENT, wide ? 1 : 0);
                if (i > 0) {
                    if (wide) params.setMarginStart(dp(8));
                    else params.topMargin = dp(8);
                }
                options.getChildAt(i).setLayoutParams(params);
            }
        };
    }

    private void buildEffects() {
        LinearLayout page = rows;
        rows = panel();
        add(page, rows, 0);
        for (GameOptions.Effect effect : GameOptions.EFFECTS) {
            if (effect.toggle()) optionToggle(effect.label(), effect.option());
            else optionSlider(effect);
        }
    }

    private void optionSlider(GameOptions.Effect effect) {
        Button button = row("", false);
        refresh(() -> {
            float value = requested[effect.option().ordinal()];
            String amount = Float.isFinite(value) ? effect.amount(labels, value) : text(R.string.launcher_graphics_default);
            button.setText(LauncherScreen.optionValue(labels, text(effect.label()), amount));
        });
        button.setOnClickListener(view -> pushPage(effect.label(), () -> buildEffectSlider(effect)));
    }

    private void buildEffectSlider(GameOptions.Effect effect) {
        LinearLayout page = rows;
        rows = panel();
        add(page, rows, 0);
        TextView value = label("", 22, LauncherScreen.GOLD);
        value.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        add(rows, value, 0);
        SeekBar slider = LauncherScreen.slider(activity);
        slider.setContentDescription(text(effect.label()));
        slider.setMax(Math.round((effect.max() - effect.min()) / effect.step()));
        float current = requested[effect.option().ordinal()];
        float initial = Float.isFinite(current) ? current : effect.initial();
        slider.setProgress(Math.round((initial - effect.min()) / effect.step()));
        value.setText(effect.amount(labels, effectValue(effect, slider.getProgress())));
        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean fromUser) {
                value.setText(effect.amount(labels, effectValue(effect, progress)));
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {}
        });
        add(rows, slider, 8);
        Button apply = row(text(android.R.string.ok), true);
        apply.setOnClickListener(view -> {
            store(effect.option(), effectValue(effect, slider.getProgress()));
            goBack();
        });
        Button defaults = row(text(R.string.launcher_graphics_default), false);
        defaults.setOnClickListener(view -> {
            store(effect.option(), Float.NaN);
            goBack();
        });
    }

    private static float effectValue(GameOptions.Effect effect, int progress) {
        return effect.min() + effect.step() * progress;
    }

    private int rendererNoteResource() {
        if (GraphicsRenderer.requested(activity) != GraphicsRenderer.VULKAN) {
            return R.string.launcher_renderer_next_start;
        }
        return GraphicsRenderer.deviceAdvertisesVulkan(activity)
                ? R.string.launcher_renderer_vulkan_experimental : R.string.launcher_renderer_vulkan_unavailable;
    }

    private void resolution() {
        String[] choices = new String[8];
        for (int i = 0; i < choices.length; ++i) {
            float scale = (i + 1) * .5f;
            choices[i] = text(R.string.launcher_graphics_resolution_value, Math.round(512 * scale),
                    Math.round(448 * scale), text(R.string.game_times, scale));
        }
        withDefault(R.string.launcher_graphics_resolution, choices, () -> {
            float scale = requested[RENDER_SCALE.ordinal()];
            return Float.isFinite(scale) ? Math.round(scale * 2) : 0;
        }, index -> store(RENDER_SCALE, index == 0 ? Float.NaN : index * .5f));
    }

    private void optionToggle(int title, GameOptions.Option option) {
        optionChoice(title, option, new String[] {text(R.string.launcher_graphics_off), text(R.string.launcher_graphics_on)});
    }

    private void optionChoice(int title, GameOptions.Option option, String[] choices) {
        withDefault(title, choices, () -> {
            float value = requested[option.ordinal()];
            return Float.isFinite(value) ? 1 + Math.round(value) : 0;
        }, index -> store(option, index == 0 ? Float.NaN : index - 1));
    }

    private void store(GameOptions.Option option, float value) {
        GameOptions.store(activity, option, value);
        requested = GameOptions.requested(activity);
        refreshVisiblePages();
    }

    private void refresh(Runnable label) {
        pages.getLast().refresh().add(label);
    }

    private void refreshVisiblePages() {
        for (Page page : pages) page.refresh().forEach(Runnable::run);
    }

    private void withDefault(int title, String[] items, IntSupplier selected, IntConsumer change) {
        String[] choices = new String[items.length + 1];
        choices[0] = text(R.string.launcher_graphics_default);
        System.arraycopy(items, 0, choices, 1, items.length);
        choice(title, choices, selected, change);
    }

    private void choice(int title, String[] choices, IntSupplier selected, IntConsumer change) {
        Button button = row("", false);
        refresh(() -> button.setText(LauncherScreen.optionValue(labels, text(title),
                choices[Math.max(0, Math.min(choices.length - 1, selected.getAsInt()))])));
        button.setOnClickListener(view -> pushPage(title, () -> {
            LinearLayout page = rows;
            rows = panel();
            add(page, rows, 0);
            int current = selected.getAsInt();
            for (int i = 0; i < choices.length; ++i) {
                int index = i;
                Button answer = row(choices[i], current == i);
                answer.setSelected(current == i);
                answer.setOnClickListener(item -> {
                    change.accept(index);
                    goBack();
                });
            }
        }));
    }

    private Button row(String title, boolean highlighted) {
        Button button = action(title, highlighted);
        add(rows, button, 8);
        return button;
    }

    private Button action(String title, boolean highlighted) {
        Button button = LauncherScreen.action(activity, title, 0);
        select(button, highlighted);
        return button;
    }

    private static void select(Button button, boolean highlighted) {
        button.setSelected(highlighted);
        LauncherScreen.styleAction(button, highlighted);
    }

    private LinearLayout.LayoutParams groupLayout(boolean wide, boolean second) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                wide ? 0 : MATCH_PARENT, WRAP_CONTENT, wide ? 1 : 0);
        if (second) {
            if (wide) params.setMarginStart(dp(14));
            else params.topMargin = dp(14);
        }
        return params;
    }

    private LinearLayout panel() {
        LinearLayout panel = vertical();
        panel.setBackground(LauncherScreen.panel(activity));
        panel.setPadding(dp(16), dp(12), dp(16), dp(16));
        return panel;
    }

    private LinearLayout vertical() {
        LinearLayout layout = new LinearLayout(activity);
        layout.setOrientation(LinearLayout.VERTICAL);
        return layout;
    }

    private void add(LinearLayout parent, View view, int margin) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT);
        params.topMargin = dp(margin);
        parent.addView(view, params);
    }

    private TextView label(String text, int size, int color) {
        return LauncherScreen.label(activity, text, size, color);
    }

    private TextView note(int resource, boolean heading) {
        TextView view = label(text(resource), heading ? 18 : 15, heading ? LauncherScreen.GOLD : LauncherScreen.MUTED);
        if (heading) {
            view.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            view.setAccessibilityHeading(true);
        }
        add(rows, view, heading ? 0 : 8);
        return view;
    }

    private final class WidthLayout extends LinearLayout {
        private IntConsumer onWidthChanged;
        private int contentWidth = -1;

        WidthLayout() {
            super(activity);
        }

        @Override protected void onMeasure(int widthSpec, int heightSpec) {
            int width = MeasureSpec.getSize(widthSpec) - getPaddingLeft() - getPaddingRight();
            if (width != contentWidth) {
                contentWidth = width;
                onWidthChanged.accept(width);
            }
            super.onMeasure(widthSpec, heightSpec);
        }
    }

    private int widthForText(int widthDp) {
        float fontScale = activity.getResources().getConfiguration().fontScale;
        return Math.round(dp(widthDp) * Math.max(1f, fontScale));
    }

    private int dp(int value) { return LauncherScreen.dp(activity, value); }
    private String[] strings(int resource) { return labels.getResources().getStringArray(resource); }
    private String text(int resource, Object... args) { return labels.getString(resource, args); }
}
