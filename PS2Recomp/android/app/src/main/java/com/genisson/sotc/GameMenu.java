package com.genisson.sotc;

import static com.genisson.sotc.GameOptions.Option.*;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.os.Build;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.WindowMetrics;
import android.window.OnBackInvokedDispatcher;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.Consumer;
import java.util.function.IntConsumer;
import java.util.function.IntSupplier;

final class GameMenu {
    private static final String MENU_LANGUAGE = "menu_language";
    private static final int SAVE = 0;
    private static final int DELETE = 2;

    private enum Page {
        HOME(R.string.game_options), QUALITY(R.string.game_quality), EFFECTS(R.string.game_effects),
        AV(R.string.game_av), CONTROLS(R.string.game_controls), STATES(R.string.game_states),
        ACHIEVEMENTS(R.string.achievement_title);

        final int title;
        Page(int title) { this.title = title; }
    }

    private final NativeGameActivity activity;
    private final TouchControlsView controls;
    private final GameOptions options;
    private final SharedPreferences display;
    private String launchLanguage;
    private final Runnable refreshDisplay;
    private final Runnable editControls;
    private final Runnable onClosed;

    private Context labels;
    private AlertDialog dialog;
    private AlertDialog prompt;
    private LauncherControls physicalControls;
    private MenuPanel panel;
    private LinearLayout content;
    private Button presetButton;
    private Page currentPage;

    GameMenu(NativeGameActivity activity, TouchControlsView controls, GameOptions options,
            SharedPreferences display, String launchLanguage, Runnable refreshDisplay,
            Runnable editControls, Runnable onClosed) {
        this.activity = activity;
        this.controls = controls;
        this.options = options;
        this.display = display;
        this.launchLanguage = launchLanguage;
        this.refreshDisplay = refreshDisplay;
        this.editControls = editControls;
        this.onClosed = onClosed;
        applyLocale();
    }

    boolean isShowing() {
        return dialog != null && dialog.isShowing();
    }

    Context labels() { return labels; }

    void setLaunchLanguage(String language) {
        launchLanguage = language;
        applyLocale();
        if (isShowing()) showPage(currentPage);
    }

    void show() {
        AlertDialog.Builder builder = new AlertDialog.Builder(activity);
        panel = new MenuPanel(builder.getContext());
        panel.back.setOnClickListener(view -> {
            // The main page has nothing to go back to: its place holds the way out of the game.
            if (currentPage == Page.HOME) confirmExit();
            else showPage(Page.HOME);
        });
        panel.resume.setOnClickListener(view -> dialog.dismiss());
        content = panel.entries;
        dialog = builder.setView(panel).create();
        dialog.setOnDismissListener(ignored -> {
            dialog = null;
            onClosed.run();
        });
        showPage(Page.HOME);
        dialog.show();
        onViewportChanged();
        if (Build.VERSION.SDK_INT >= 33 && dialog.getOnBackInvokedDispatcher() != null) {
            dialog.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::back);
        } else {
            dialog.setOnKeyListener((ignored, key, event) -> {
                if (key != android.view.KeyEvent.KEYCODE_BACK) return false;
                if (event.getAction() == android.view.KeyEvent.ACTION_UP) back();
                return true;
            });
        }
    }

    void onViewportChanged() {
        if (!isShowing()) return;
        Rect safe = dialogArea();
        int margin = LauncherScreen.dp(activity, 12);
        int width = Math.max(1, Math.min(LauncherScreen.dp(activity, 560), safe.width() - 2 * margin));
        int height = Math.max(1, safe.height() - 2 * margin);
        panel.setViewport(width, height);
        setDialogWidth(dialog, width);
        if (prompt != null) setDialogWidth(prompt, width);
    }

    private Rect dialogArea() {
        WindowManager manager = activity.getWindowManager();
        if (Build.VERSION.SDK_INT >= 30) {
            WindowMetrics metrics = manager.getCurrentWindowMetrics();
            Rect window = metrics.getBounds();
            return GameWindowInsets.safeBounds(window.width(), window.height(), metrics.getWindowInsets(), true);
        }
        View decor = activity.getWindow().getDecorView();
        return GameWindowInsets.safeBounds(decor.getWidth(), decor.getHeight(), decor.getRootWindowInsets(), true);
    }

    private static void setDialogWidth(AlertDialog dialog, int width) {
        Window window = dialog.getWindow();
        if (window != null && window.getAttributes().width != width) {
            window.setLayout(width, ViewGroup.LayoutParams.WRAP_CONTENT);
        }
    }

    void dispose() {
        if (physicalControls != null) physicalControls.dismiss();
        if (prompt != null) prompt.dismiss();
        if (dialog != null) {
            dialog.setOnDismissListener(null);
            dialog.dismiss();
            dialog = null;
        }
    }

    private void back() {
        if (dialog == null) return;
        if (currentPage == Page.HOME) dialog.dismiss();
        else showPage(Page.HOME);
    }

    private void applyLocale() {
        String language = display.getString(MENU_LANGUAGE, launchLanguage);
        labels = LauncherLanguage.localized(activity, language);
        controls.setLabels(labels);
    }

    private void showPage(Page page) {
        currentPage = page;
        presetButton = null;
        content.removeAllViews();
        panel.showPage(text(page.title), text(page == Page.HOME ? R.string.game_exit : R.string.game_menu_back),
                text(R.string.game_resume));
        dialog.getWindow().setTitle(text(page.title));
        switch (page) {
            case HOME:
                pageButton(Page.QUALITY, R.drawable.ic_launcher_settings);
                pageButton(Page.EFFECTS, R.drawable.ic_launcher_textures);
                pageButton(Page.AV, R.drawable.ic_launcher_screen);
                pageButton(Page.CONTROLS, R.drawable.ic_launcher_controls);
                pageButton(Page.STATES, R.drawable.ic_launcher_save);
                pageButton(Page.ACHIEVEMENTS, R.drawable.ic_launcher_trophy);
                panel.pairEntries();
                multiplayerRow();
                break;
            case CONTROLS:
                buildControls();
                break;
            case QUALITY: {
                showRenderer();
                float[] values = rendererValues();
                if (values != null) buildQuality(values);
                break;
            }
            case EFFECTS: {
                float[] values = rendererValues();
                if (values != null) buildEffects(values);
                break;
            }
            case AV:
                buildAudioVideo();
                break;
            case STATES:
                buildStates();
                break;
            case ACHIEVEMENTS:
                AchievementPanel.populate(labels, content);
                break;
        }
    }

    // Shown only during a LAN session, which starts from the game's title menu.
    private void multiplayerRow() {
        int status = activity.coopStatus();
        if (status == NativeGameActivity.COOP_OFF) return;
        String detail = activity.coopDetail();
        String state;
        switch (status) {
            case NativeGameActivity.COOP_HOSTING:
                state = text(R.string.game_coop_hosting, detail);
                break;
            case NativeGameActivity.COOP_HOSTING_GUEST:
                state = text(R.string.game_coop_with, detail);
                break;
            case NativeGameActivity.COOP_CONNECTING:
                state = text(R.string.game_coop_connecting);
                break;
            default:
                state = text(R.string.game_coop_joined, detail);
                break;
        }
        button(text(R.string.game_option_value, text(R.string.game_coop), state), () ->
                showPrompt(new AlertDialog.Builder(activity).setMessage(text(R.string.game_coop_leave_confirm))
                        .setNegativeButton(text(android.R.string.cancel), null)
                        .setPositiveButton(text(R.string.game_coop_leave), (ignored, which) -> {
                            activity.leaveCoop();
                            showPage(Page.HOME);
                        })));
    }

    private void confirmExit() {
        showPrompt(new AlertDialog.Builder(activity).setMessage(text(R.string.game_exit_confirm))
                .setNegativeButton(text(android.R.string.cancel), null)
                .setPositiveButton(text(R.string.game_exit), (ignored, which) -> activity.finish()));
    }

    private float[] rendererValues() {
        float[] values = options.values();
        if (values == null) {
            note(options.supported() ? R.string.game_starting_options : R.string.game_legacy_options);
        }
        return values;
    }

    private void showRenderer() {
        if (!BuildConfig.EXPERIMENTAL_VULKAN) {
            note(R.string.game_renderer_gles_status);
            return;
        }
        int active = activity.activeRenderer();
        if (active == GraphicsRenderer.AUTOMATIC) return;
        note(text(R.string.game_renderer_active,
                text(active == GraphicsRenderer.VULKAN ? R.string.game_renderer_vulkan : R.string.game_renderer_gles)));
        if (activity.requestedRenderer() == GraphicsRenderer.VULKAN && active == GraphicsRenderer.OPENGL_ES) {
            note(R.string.game_renderer_vulkan_fallback);
        }
    }

    private void buildQuality(float[] values) {
        String[] profiles = strings(R.array.game_profiles);
        presetButton = choice(R.string.game_preset, profiles, () -> selectedPreset(profiles), profiles.length - 1, index -> {
            options.set(PRESET, index);
            showPage(Page.QUALITY);
        });
        optionSlider(R.string.game_scale, R.string.game_times, values, RENDER_SCALE, .5f, 4f, .5f);
        int capabilities = options.capabilities();
        optionalToggle(R.string.game_fxaa, values, ANTI_ALIASING, capabilities);
        String[] filters = strings(R.array.game_filters);
        int count = Math.max(3, Math.min(filters.length, (capabilities >> GameOptions.TEXTURE_LIMIT_SHIFT) + 1));
        optionChoice(R.string.game_texture_filter, values, TEXTURE_FILTER, Arrays.copyOf(filters, count));
        if (count < filters.length) note(R.string.game_anisotropy_limit);
        optionChoice(R.string.game_model_detail, values, MODEL_DETAIL, strings(R.array.game_model_levels));
        optionChoice(R.string.game_effect_detail, values, EFFECT_DETAIL, strings(R.array.game_effect_levels));
    }

    private void buildEffects(float[] values) {
        for (GameOptions.Effect effect : GameOptions.EFFECTS) {
            if (effect.toggle()) {
                optionToggle(effect.label(), values, effect.option());
            } else {
                optionSlider(effect.label(), effect.unit(), values, effect.option(),
                        effect.min(), effect.max(), effect.step());
            }
        }
    }

    private void buildAudioVideo() {
        float[] values = rendererValues();
        if (values == null) {
            toggle(R.string.game_adaptive_widescreen,
                    display.getBoolean(NativeGameActivity.ADAPTIVE_WIDESCREEN, true), true, this::setWide);
        } else {
            String[] screenModes = strings(R.array.game_screen_modes);
            int selected = display.getBoolean(NativeGameActivity.ADAPTIVE_WIDESCREEN, true)
                    ? 0 : index(values, SCREEN_MODE) + 1;
            choice(R.string.game_screen, screenModes, selected, screenModes.length, index -> {
                options.set(SCREEN_MODE, Math.max(0, index - 1));
                setWide(index == 0);
            });
            int capabilities = options.capabilities();
            optionalToggle(R.string.game_vsync, values, VSYNC, capabilities);
            optionalToggle(R.string.game_fsr, values, UPSCALE_FSR, capabilities);
            if (options.available(FRAME_GENERATION, capabilities)) {
                String[] levels = strings(R.array.game_frame_generation_levels);
                choice(R.string.game_frame_generation, levels,
                        GameOptions.generationLevel(values[FRAME_GENERATION.ordinal()]), levels.length,
                        level -> options.set(FRAME_GENERATION, GameOptions.generationValue(level)));
                note(R.string.game_frame_generation_help);
            } else {
                optionalToggle(R.string.game_frame_generation, values, FRAME_GENERATION, capabilities);
            }
            optionToggle(R.string.game_cap30, values, CAP_30);
            optionToggle(R.string.game_show_fps, values, SHOW_FPS);
            if (activity.canMoveFps()) {
                String[] positions = strings(R.array.game_fps_positions);
                choice(R.string.game_fps_position, positions, GameOptions.fpsPosition(activity).ordinal(),
                        positions.length, index -> activity.moveFps(FpsPosition.values()[index]));
            }
            slider(R.string.game_volume, R.string.game_percent, values[VOLUME.ordinal()] / 10,
                    0f, 1f, .1f, value -> options.set(VOLUME, Math.round(value * 10)));
        }

        String[] languages = new String[LauncherLanguage.NAMES.length + 1];
        languages[0] = text(R.string.game_follow_launcher);
        System.arraycopy(LauncherLanguage.NAMES, 0, languages, 1, LauncherLanguage.NAMES.length);
        int language = LauncherLanguage.indexOf(display.getString(MENU_LANGUAGE, null)) + 1;
        choice(R.string.game_menu_language, languages, language, languages.length, index -> {
            SharedPreferences.Editor editor = display.edit();
            if (index == 0) editor.remove(MENU_LANGUAGE);
            else editor.putString(MENU_LANGUAGE, LauncherLanguage.CODES[index - 1]);
            editor.apply();
            applyLocale();
            showPage(Page.AV);
        });
    }

    private void setWide(boolean enabled) {
        display.edit().putBoolean(NativeGameActivity.ADAPTIVE_WIDESCREEN, enabled).apply();
        refreshDisplay.run();
    }

    private void buildControls() {
        button(R.string.controller_physical_title, () -> {
            physicalControls = new LauncherControls(activity, labels, controls::reloadSettings);
            physicalControls.show(() -> physicalControls = null);
        });
        toggle(R.string.game_touch_controls, controls.areGameplayControlsEnabled(), true,
                controls::setGameplayControlsEnabled);
        toggle(R.string.game_hide_touch_with_controller, controls.hidesWithController(), true,
                controls::setHideWithController);
        toggle(R.string.game_show_menu_button, controls.showsMenuButton(), true, controls::setShowMenuButton);
        button(R.string.game_move_buttons, () -> {
            editControls.run();
            dialog.dismiss();
        });
        slider(R.string.game_control_scale, R.string.game_percent, controls.getControlScale(),
                .7f, 1.3f, .01f, controls::setControlScale);
        slider(R.string.game_control_opacity, R.string.game_percent, controls.getOpacity(),
                .2f, 1f, .01f, controls::setOpacity);
        slider(R.string.game_camera_sensitivity, R.string.game_times, controls.getCameraSensitivity(),
                .35f, 2.5f, .05f, controls::setCameraSensitivity);
        toggle(R.string.game_invert_horizontal, controls.isCameraXInverted(), true,
                value -> controls.setInvertCamera(value, controls.isCameraYInverted()));
        toggle(R.string.game_invert_vertical, controls.isCameraYInverted(), true,
                value -> controls.setInvertCamera(controls.isCameraXInverted(), value));
        button(R.string.game_reset_controls, () -> {
            controls.resetSettings();
            showPage(Page.CONTROLS);
        });
    }

    private void buildStates() {
        if (!options.supported() || (options.capabilities() & GameOptions.SAVE_STATES) == 0) {
            note(R.string.game_states_unavailable);
            return;
        }
        String[] slots = NativeGameActivity.nativeStateSlots();
        if (slots == null) {
            note(R.string.game_states_busy);
            return;
        }
        for (int i = 0; i < slots.length; i++) {
            int slot = i;
            String title = slot == 0 ? text(R.string.game_state_quick) : text(R.string.game_state_slot, slot);
            boolean exists = !slots[slot].isEmpty();
            String detail = exists ? slots[slot] : text(R.string.game_state_empty);
            button(LauncherScreen.optionValue(labels, title, detail), () -> selectState(slot, title, exists));
        }
    }

    private void selectState(int slot, String title, boolean exists) {
        String[] actions = exists ? strings(R.array.game_state_actions)
                : new String[]{ text(R.string.game_state_save) };
        showPrompt(new AlertDialog.Builder(activity).setTitle(title)
                .setItems(actions, (ignored, action) -> {
                    if (exists) {
                        showPrompt(new AlertDialog.Builder(activity)
                                .setMessage(text(R.string.game_state_confirm, actions[action], title))
                                .setNegativeButton(text(android.R.string.cancel), null)
                                .setPositiveButton(actions[action], (confirm, which) -> runState(action, slot)));
                    } else {
                        runState(SAVE, slot);
                    }
                }));
    }

    private void runState(int action, int slot) {
        if (action < SAVE || action > DELETE || !NativeGameActivity.nativeRequestState(action, slot)) {
            Toast.makeText(activity, text(R.string.game_states_busy), Toast.LENGTH_SHORT).show();
            return;
        }
        dialog.dismiss(); // The state manager runs the queued request on the guest thread.
    }

    private void optionSlider(int name, int unit, float[] values, GameOptions.Option option,
            float min, float max, float step) {
        slider(name, unit, values[option.ordinal()], min, max, step, value -> setOption(option, value));
    }

    private void optionChoice(int name, float[] values, GameOptions.Option option, String[] choices) {
        choice(name, choices, Math.min(index(values, option), choices.length - 1), choices.length,
                value -> setOption(option, value));
    }

    private void optionToggle(int name, float[] values, GameOptions.Option option) {
        toggle(name, values[option.ordinal()] != 0, true, value -> options.set(option, value ? 1 : 0));
    }

    private void optionalToggle(int name, float[] values, GameOptions.Option option, int capabilities) {
        boolean available = options.available(option, capabilities);
        toggle(name, available && values[option.ordinal()] != 0, available,
                value -> setOption(option, value ? 1 : 0));
        if (!available) note(R.string.game_graphics_unavailable);
    }

    private static int index(float[] values, GameOptions.Option option) {
        return Math.round(values[option.ordinal()]);
    }

    private void setOption(GameOptions.Option option, float value) {
        options.set(option, value);
        if (presetButton != null) {
            String[] profiles = strings(R.array.game_profiles);
            presetButton.setText(LauncherScreen.optionValue(labels, text(R.string.game_preset),
                    profiles[selectedPreset(profiles)]));
        }
    }

    private int selectedPreset(String[] profiles) {
        float[] values = options.values();
        return values == null ? profiles.length - 1
                : Math.max(0, Math.min(index(values, PRESET), profiles.length - 1));
    }

    private void choice(int name, String[] choices, int selected, int selectable, IntConsumer change) {
        int[] selectedValue = {selected};
        choice(name, choices, () -> selectedValue[0], selectable, index -> {
            selectedValue[0] = index;
            change.accept(index);
        });
    }

    private Button choice(int name, String[] choices, IntSupplier selected, int selectable, IntConsumer change) {
        int initial = Math.max(0, Math.min(selected.getAsInt(), choices.length - 1));
        Button entry = button(LauncherScreen.optionValue(labels, text(name), choices[initial]), null);
        entry.setOnClickListener(view -> {
            int index = selected.getAsInt();
            AlertDialog.Builder builder = new AlertDialog.Builder(activity).setTitle(text(name))
                    .setSingleChoiceItems(Arrays.copyOf(choices, selectable),
                            index < selectable ? index : -1, (choice, value) -> {
                                choice.dismiss();
                                change.accept(value);
                                entry.setText(LauncherScreen.optionValue(labels, text(name), choices[value]));
                            }).setNegativeButton(text(android.R.string.cancel), null);
            showPrompt(builder);
        });
        return entry;
    }

    private void toggle(int name, boolean checked, boolean enabled, Consumer<Boolean> change) {
        CheckBox check = LauncherScreen.toggle(activity, text(name));
        check.setChecked(checked);
        check.setEnabled(enabled);
        check.setOnCheckedChangeListener((view, value) -> change.accept(value));
        content.addView(check, new LinearLayout.LayoutParams(-1, -2));
    }

    private void slider(int name, int unit, float value, float min, float max, float step,
            Consumer<Float> change) {
        TextView label = LauncherScreen.label(activity, "", 16, LauncherScreen.CREAM);
        label.setPadding(0, LauncherScreen.dp(activity, 10), 0, 0);
        SeekBar seek = LauncherScreen.slider(activity);
        seek.setContentDescription(text(name));
        seek.setMax(Math.round((max - min) / step));
        seek.setProgress(Math.round((value - min) / step));
        label.setText(sliderText(name, unit, value));
        content.addView(label);
        content.addView(seek);
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean fromUser) {
                if (fromUser) {
                    float next = min + step * progress;
                    label.setText(sliderText(name, unit, next));
                    change.accept(next);
                }
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {}
        });
    }

    private CharSequence sliderText(int name, int unit, float value) {
        String amount;
        if (unit == R.string.game_percent) {
            amount = text(unit, Math.round(value * 100));
        } else if (unit == R.string.game_times) {
            amount = text(unit, value);
        } else {
            amount = Integer.toString(Math.round(value));
        }
        return LauncherScreen.optionValue(labels, text(name), amount);
    }

    private Button button(int title, Runnable click) { return button(text(title), click); }

    private Button button(CharSequence title, Runnable click) { return button(title, 0, click); }

    private Button button(CharSequence title, int icon, Runnable click) {
        Button button = LauncherScreen.action(activity, title, icon);
        LauncherScreen.styleAction(button, false);
        if (click != null) button.setOnClickListener(view -> click.run());
        LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(-1, -2);
        place.topMargin = LauncherScreen.dp(activity, 8);
        content.addView(button, place);
        return button;
    }

    private void pageButton(Page page, int icon) {
        button(text(page.title), icon, () -> showPage(page));
    }

    private void note(int message) { note(text(message)); }

    private void note(String message) {
        TextView text = LauncherScreen.label(activity, message, 15, LauncherScreen.MUTED);
        text.setPadding(0, LauncherScreen.dp(activity, 6), 0, LauncherScreen.dp(activity, 2));
        content.addView(text);
    }

    private void showPrompt(AlertDialog.Builder builder) {
        AlertDialog next = builder.create();
        prompt = next;
        next.setOnDismissListener(ignored -> {
            if (prompt == next) prompt = null;
        });
        next.show();
        onViewportChanged();
    }

    private String[] strings(int id) { return labels.getResources().getStringArray(id); }
    private String text(int id, Object... arguments) { return labels.getString(id, arguments); }

    static final class MenuPanel extends LinearLayout {
        final LinearLayout entries;
        final TextView title;
        final Button back;
        final Button resume;
        final ScrollView scroll;
        private final LinearLayout scrollingContent;
        private final LinearLayout actions;
        private int maximumHeight = Integer.MAX_VALUE;
        private boolean compact;

        MenuPanel(Context context) {
            super(context);
            setOrientation(VERTICAL);
            int padding = LauncherScreen.dp(context, 20);
            setPaddingRelative(padding, padding / 2, padding, padding / 2);

            title = new TextView(context);
            title.setTextSize(23);
            title.setTextColor(LauncherScreen.CREAM);
            title.setTypeface(Typeface.create("serif", Typeface.NORMAL));
            title.setAccessibilityHeading(true);
            title.setPadding(0, padding / 3, 0, padding / 4);
            addView(title, new LayoutParams(-1, -2));

            scroll = new ScrollView(context);
            scroll.setFillViewport(true);
            scroll.setScrollbarFadingEnabled(false);
            scroll.setScrollBarStyle(SCROLLBARS_OUTSIDE_OVERLAY);
            scrollingContent = new LinearLayout(context);
            scrollingContent.setOrientation(VERTICAL);
            entries = new LinearLayout(context);
            entries.setOrientation(VERTICAL);
            scrollingContent.addView(entries, new LayoutParams(-1, -2));
            scroll.addView(scrollingContent, new ScrollView.LayoutParams(-1, -2));
            // Keep the scroll bar in the panel's margin instead of over the rows.
            scroll.setPadding(0, 0, padding / 2, 0);
            LayoutParams viewport = new LayoutParams(-1, 0, 1);
            viewport.setMarginEnd(-padding / 2);
            addView(scroll, viewport);

            actions = new LinearLayout(context);
            actions.setGravity(Gravity.END);
            back = actionButton(context);
            resume = actionButton(context);
            actions.addView(back, new LayoutParams(-2, -2));
            actions.addView(resume, new LayoutParams(-2, -2));
            addView(actions, new LayoutParams(-1, -2));
        }

        void setViewport(int width, int height) {
            Context context = getContext();
            if (maximumHeight != height) {
                maximumHeight = height;
                requestLayout();
            }
            float textLine = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, 16,
                    getResources().getDisplayMetrics());
            boolean nextCompact = height < Math.max(LauncherScreen.dp(context, 300), 16 * textLine);
            if (nextCompact != compact) {
                // Give the controls and their labels a shared scroll area if the title and
                // action bar would take up too much of the available height.
                View focused = findFocus();
                ((ViewGroup) title.getParent()).removeView(title);
                ((ViewGroup) actions.getParent()).removeView(actions);
                compact = nextCompact;
                LinearLayout host = compact ? scrollingContent : this;
                host.addView(title, 0, new LayoutParams(-1, -2));
                host.addView(actions, compact ? 1 : host.getChildCount(), new LayoutParams(-1, -2));
                if (focused != null) focused.requestFocus();
            }

            boolean stack = width < Math.max(LauncherScreen.dp(context, 320), 22 * textLine);
            int orientation = stack ? VERTICAL : HORIZONTAL;
            if (actions.getOrientation() != orientation) {
                actions.setOrientation(orientation);
                back.setLayoutParams(new LayoutParams(stack ? -1 : -2, -2));
                resume.setLayoutParams(new LayoutParams(stack ? -1 : -2, -2));
            }
        }

        /** Lays the entries added so far two to a row, so the main page fits a phone on its side. */
        void pairEntries() {
            Context context = getContext();
            float fontScale = getResources().getConfiguration().fontScale;
            if (getResources().getConfiguration().screenWidthDp < 560 * Math.max(1f, fontScale)) return;
            List<View> pending = new ArrayList<>();
            for (int i = 0; i < entries.getChildCount(); i++) pending.add(entries.getChildAt(i));
            entries.removeAllViews();
            for (int i = 0; i < pending.size(); i += 2) {
                LinearLayout row = new LinearLayout(context);
                row.addView(pending.get(i), new LayoutParams(0, -1, 1));
                if (i + 1 < pending.size()) {
                    LayoutParams second = new LayoutParams(0, -1, 1);
                    second.setMarginStart(LauncherScreen.dp(context, 8));
                    row.addView(pending.get(i + 1), second);
                }
                LayoutParams place = new LayoutParams(-1, -2);
                place.topMargin = LauncherScreen.dp(context, 8);
                entries.addView(row, place);
            }
        }

        void showPage(String heading, String backLabel, String resumeLabel) {
            title.setText(heading);
            back.setText(backLabel);
            resume.setText(resumeLabel);
            scroll.scrollTo(0, 0);
        }

        @Override
        protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            int mode = MeasureSpec.getMode(heightMeasureSpec);
            int height = MeasureSpec.getSize(heightMeasureSpec);
            if (maximumHeight != Integer.MAX_VALUE
                    && (mode == MeasureSpec.UNSPECIFIED || height > maximumHeight)) {
                heightMeasureSpec = MeasureSpec.makeMeasureSpec(maximumHeight, MeasureSpec.AT_MOST);
            }
            super.onMeasure(widthMeasureSpec, heightMeasureSpec);
        }

        private static Button actionButton(Context context) {
            Button button = new Button(context, null, android.R.attr.borderlessButtonStyle);
            button.setAllCaps(false);
            button.setTextSize(16);
            button.setTextColor(LauncherScreen.GOLD);
            button.setMinHeight(LauncherScreen.dp(context, 48));
            return button;
        }
    }
}
