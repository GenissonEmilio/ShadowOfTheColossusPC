package com.genisson.sotc;

import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;
import static com.genisson.sotc.AndroidController.Control.*;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.os.Build;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.ImageView;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

final class LauncherControls {
    private static final AndroidController.Control[] CONTROLS = AndroidController.Control.values();
    private static final int MAX_DEADZONE_PERCENT = 90;
    private static final int BORDER = 0xff554633;
    private static final long TEST_BACK_HOLD_MS = 600;

    private final Activity activity;
    private final Context labels;
    private final String[] controlNames;
    private final String[] playStationNames;
    private AndroidController controller;
    private Dialog dialog;
    private ScrollView scroll;
    private ControllerPreviewView preview;
    private TextView deviceName;
    private TextView status;
    private TextView activityLabel;
    private TextView deadzoneValue;
    private TextView step;
    private TextView instruction;
    private TextView error;
    private Button chooseDevice;
    private Button testInput;
    private Button back;
    private Button automatic;
    private Button previous;
    private Button skip;
    private Button save;
    private LinearLayout settings;
    private LinearLayout touchSettings;
    private FrameLayout touchPreviewFrame;
    private TouchControlsView touchPreview;
    private boolean touchSelected;
    private final Runnable touchChanged;
    private LinearLayout wizard;
    private SeekBar deadzone;
    private int deviceId = -1;
    private int draggingDeviceId = -1;
    private boolean mappingVisible;
    private boolean testing;
    private int navigationDevice = -1;
    private int navigationButtons;
    private boolean directionHeld;
    private long testBackDown = -1;

    LauncherControls(Activity activity, Context labels) {
        this(activity, labels, () -> {});
    }

    /** {@code touchChanged} runs after the touch layout or tuning was edited here. */
    LauncherControls(Activity activity, Context labels, Runnable touchChanged) {
        this.activity = activity;
        this.touchChanged = touchChanged;
        this.labels = labels;
        controlNames = labels.getResources().getStringArray(R.array.controller_controls);
        playStationNames = labels.getResources().getStringArray(R.array.controller_playstation_face);
    }

    void show() {
        show(() -> {});
    }

    void show(Runnable onDismissed) {
        dialog = new Dialog(activity, android.R.style.Theme_Material_NoActionBar) {
            @Override public boolean dispatchKeyEvent(KeyEvent event) {
                int key = event.getKeyCode();
                if (key == KeyEvent.KEYCODE_BACK || key == KeyEvent.KEYCODE_ESCAPE) {
                    if (event.getAction() == KeyEvent.ACTION_UP && !event.isCanceled()) goBack();
                    return true;
                }
                boolean capturing = controller != null && controller.mappingControl() != null;
                if (controller != null && controller.onKey(event)) {
                    if (!capturing && !event.isCanceled()) navigate(event.getDeviceId(), event.getEventTime());
                    return true;
                }
                return super.dispatchKeyEvent(event);
            }

            @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
                boolean capturing = controller != null && controller.mappingControl() != null;
                if (controller != null && controller.onMotion(event)) {
                    if (!capturing) navigate(event.getDeviceId(), event.getEventTime());
                    return true;
                }
                return super.dispatchGenericMotionEvent(event);
            }

            @Override public void onWindowFocusChanged(boolean focused) {
                super.onWindowFocusChanged(focused);
                if (!focused && controller != null) {
                    resetNavigation();
                    controller.clearInput();
                }
            }
        };
        dialog.setOwnerActivity(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(buildScreen());
        dialog.setOnDismissListener(ignored -> {
            controller.close();
            controller = null;
            dialog = null;
            onDismissed.run();
        });
        if (Build.VERSION.SDK_INT >= 33) {
            dialog.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::goBack);
        }
        Window window = dialog.getWindow();
        window.setBackgroundDrawable(new ColorDrawable(LauncherScreen.BACKGROUND));
        if (Build.VERSION.SDK_INT >= 30) window.setDecorFitsSystemWindows(false);
        controller = new AndroidController(activity, this::refresh);
        refresh();
        dialog.show();
        window.setLayout(MATCH_PARENT, MATCH_PARENT);
    }

    void dismiss() {
        if (dialog != null) dialog.dismiss();
    }

    private LinearLayout buildScreen() {
        LinearLayout root = vertical();
        root.setBackgroundColor(LauncherScreen.BACKGROUND);
        root.setOnApplyWindowInsetsListener((view, insets) -> {
            if (Build.VERSION.SDK_INT >= 30) {
                Insets safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
            }
            return insets;
        });
        LinearLayout header = new LinearLayout(activity);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(20), dp(12), dp(20), dp(12));
        add(root, header, 0);
        back = LauncherScreen.action(activity, text(R.string.launcher_settings_back_button, "").trim(), 0);
        LauncherScreen.styleAction(back, false);
        back.setMinimumWidth(dp(48));
        back.setContentDescription(text(R.string.game_menu_back));
        back.setTooltipText(text(R.string.game_menu_back));
        back.setOnClickListener(ignored -> goBack());
        header.addView(back, new LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT));
        TextView title = label(text(R.string.launcher_controls), 25, LauncherScreen.CREAM);
        title.setGravity(Gravity.CENTER);
        title.setTypeface(Typeface.create("serif", Typeface.NORMAL));
        title.setAccessibilityHeading(true);
        title.setPadding(dp(8), 0, dp(8), 0);
        header.addView(title, new LinearLayout.LayoutParams(0, WRAP_CONTENT, 1));
        View divider = new View(activity);
        divider.setBackgroundColor(BORDER);
        root.addView(divider, new LinearLayout.LayoutParams(MATCH_PARENT, dp(1)));

        scroll = new ScrollView(activity);
        scroll.setFillViewport(true);
        root.addView(scroll, new LinearLayout.LayoutParams(MATCH_PARENT, 0, 1));
        FrameLayout frame = new FrameLayout(activity);
        frame.setPadding(dp(20), dp(16), dp(20), dp(24));
        scroll.addView(frame, new ScrollView.LayoutParams(MATCH_PARENT, WRAP_CONTENT));
        LinearLayout left = buildPreview();
        LinearLayout right = buildActions();
        LinearLayout columns = new LinearLayout(activity) {
            private boolean wide;

            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                int width = Math.min(MeasureSpec.getSize(widthSpec), dp(940));
                float fontScale = activity.getResources().getConfiguration().fontScale;
                boolean split = width >= dp(600) * Math.max(1f, fontScale);
                if (split != wide) {
                    wide = split;
                    setOrientation(wide ? HORIZONTAL : VERTICAL);
                    left.setLayoutParams(new LayoutParams(wide ? 0 : MATCH_PARENT, WRAP_CONTENT, wide ? 3 : 0));
                    LayoutParams side = new LayoutParams(wide ? 0 : MATCH_PARENT, WRAP_CONTENT, wide ? 2 : 0);
                    side.setMarginStart(wide ? dp(14) : 0);
                    side.topMargin = wide ? 0 : dp(12);
                    right.setLayoutParams(side);
                }
                super.onMeasure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), heightSpec);
            }
        };
        columns.setOrientation(LinearLayout.VERTICAL);
        frame.addView(columns, new FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT, Gravity.CENTER_HORIZONTAL));
        add(columns, left, 0);
        add(columns, right, 12);
        return root;
    }

    private LinearLayout buildPreview() {
        LinearLayout panel = panel();
        deviceName = label("", 21, LauncherScreen.CREAM);
        deviceName.setAccessibilityHeading(true);
        add(panel, deviceName, 0);
        chooseDevice = button(panel, R.string.controller_choose, false, this::chooseDevice);
        status = label("", 14, LauncherScreen.GOLD);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        add(panel, status, 6);
        preview = new ControllerPreviewView(activity);
        preview.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        add(panel, preview, 8);
        add(panel, buildTouchPreview(), 8);
        activityLabel = label("", 14, LauncherScreen.MUTED);
        activityLabel.setMinLines(2);
        add(panel, activityLabel, 2);
        testInput = button(panel, R.string.controller_test, false, () -> setTesting(!testing));
        return panel;
    }

    private LinearLayout buildActions() {
        LinearLayout actions = vertical();
        settings = panel();
        add(actions, settings, 0);
        button(settings, R.string.controller_map_manual, true, () -> {
            clearError();
            controller.startMapping(deviceId);
            scroll.scrollTo(0, 0);
        });
        automatic = button(settings, R.string.controller_restore, false, this::confirmReset);
        deadzoneValue = label("", 15, LauncherScreen.CREAM);
        deadzoneValue.setLabelFor(View.generateViewId());
        add(settings, deadzoneValue, 16);
        deadzone = new SeekBar(activity);
        deadzone.setId(deadzoneValue.getLabelFor());
        deadzone.setContentDescription(text(R.string.controller_deadzone_label));
        deadzone.setMax(MAX_DEADZONE_PERCENT);
        deadzone.setMinimumHeight(dp(48));
        ColorStateList accent = ColorStateList.valueOf(LauncherScreen.GOLD);
        deadzone.setProgressTintList(accent);
        deadzone.setThumbTintList(accent);
        deadzone.setProgressBackgroundTintList(ColorStateList.valueOf(BORDER));
        deadzone.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean fromUser) {
                setText(deadzoneValue, text(R.string.controller_deadzone_value, progress));
                if (fromUser && draggingDeviceId < 0) saveDeadzone(deviceId, progress);
            }

            @Override public void onStartTrackingTouch(SeekBar bar) {
                draggingDeviceId = deviceId;
            }

            @Override public void onStopTrackingTouch(SeekBar bar) {
                int id = draggingDeviceId;
                draggingDeviceId = -1;
                if (id == deviceId) saveDeadzone(id, bar.getProgress());
                else refresh();
            }
        });
        add(settings, deadzone, 0);

        wizard = panel();
        add(actions, wizard, 0);
        step = label("", 15, LauncherScreen.GOLD);
        step.setAccessibilityHeading(true);
        add(wizard, step, 0);
        instruction = label("", 18, LauncherScreen.CREAM);
        instruction.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        add(wizard, instruction, 8);
        previous = button(wizard, R.string.controller_previous_input, false, () -> {
            clearError();
            controller.previousMappingControl();
        });
        skip = button(wizard, R.string.controller_skip, false, () -> controller.skipMappingControl());
        save = button(wizard, R.string.controller_save, true, () -> {
            if (controller.saveMapping()) {
                clearError();
            } else showError(R.string.controller_save_failed);
        });
        button(wizard, R.string.controller_cancel_mapping, false, this::goBack);
        error = label("", 14, 0xfff1af9d);
        error.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        error.setVisibility(View.GONE);
        add(actions, error, 8);
        touchSettings = buildTouchSettings();
        add(actions, touchSettings, 0);
        button(actions, R.string.launcher_touch_help_button, false, this::showTouchHelp);
        return actions;
    }

    // Scenery with the saved touch layout on top, drawn at the screen's
    // landscape proportions so it matches what the game will show.
    private FrameLayout buildTouchPreview() {
        touchPreviewFrame = new FrameLayout(activity) {
            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                int width = MeasureSpec.getSize(widthSpec);
                android.util.DisplayMetrics screen = activity.getResources().getDisplayMetrics();
                float aspect = (float) Math.max(screen.widthPixels, screen.heightPixels)
                        / Math.max(1, Math.min(screen.widthPixels, screen.heightPixels));
                int height = Math.round(width / Math.max(1.3f, Math.min(2.4f, aspect)));
                super.onMeasure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
                        MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY));
            }
        };
        touchPreviewFrame.setClipToOutline(true);
        touchPreviewFrame.setBackground(LauncherScreen.panel(activity));
        ImageView scenery = new ImageView(activity);
        scenery.setImageResource(R.drawable.launcher_landscape);
        scenery.setScaleType(ImageView.ScaleType.CENTER_CROP);
        scenery.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        touchPreviewFrame.addView(scenery, new FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT));
        touchPreview = new TouchControlsView(labels, TouchControlsView.preferences(activity));
        touchPreview.setPreview(true);
        touchPreviewFrame.addView(touchPreview, new FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT));
        touchPreviewFrame.setContentDescription(text(R.string.touch_edit_layout));
        touchPreviewFrame.setOnClickListener(ignored -> editTouchLayout());
        return touchPreviewFrame;
    }

    private LinearLayout buildTouchSettings() {
        LinearLayout panel = panel();
        button(panel, R.string.touch_edit_layout, true, this::editTouchLayout);
        TouchControlsView touch = touchPreview;
        touchSlider(panel, R.string.game_control_scale, R.string.game_percent, touch.getControlScale(),
                .7f, 1.3f, .01f, touch::setControlScale);
        touchSlider(panel, R.string.game_control_opacity, R.string.game_percent, touch.getOpacity(),
                .2f, 1f, .01f, touch::setOpacity);
        touchSlider(panel, R.string.game_camera_sensitivity, R.string.game_times, touch.getCameraSensitivity(),
                .35f, 2.5f, .05f, touch::setCameraSensitivity);
        touchToggle(panel, R.string.game_touch_controls, touch.areGameplayControlsEnabled(),
                touch::setGameplayControlsEnabled);
        touchToggle(panel, R.string.game_hide_touch_with_controller, touch.hidesWithController(),
                touch::setHideWithController);
        touchToggle(panel, R.string.game_show_menu_button, touch.showsMenuButton(), touch::setShowMenuButton);
        touchToggle(panel, R.string.game_invert_horizontal, touch.isCameraXInverted(),
                value -> touch.setInvertCamera(value, touch.isCameraYInverted()));
        touchToggle(panel, R.string.game_invert_vertical, touch.isCameraYInverted(),
                value -> touch.setInvertCamera(touch.isCameraXInverted(), value));
        button(panel, R.string.game_reset_controls, false, () -> new AlertDialog.Builder(activity)
                .setTitle(text(R.string.game_reset_controls))
                .setMessage(text(R.string.touch_reset_help))
                .setNegativeButton(text(R.string.game_close), null)
                .setPositiveButton(text(R.string.game_reset_controls), (ignored, which) -> {
                    touchPreview.resetSettings();
                    rebuildTouchSettings();
                    touchChanged.run();
                }).show());
        return panel;
    }

    private void rebuildTouchSettings() {
        LinearLayout parent = (LinearLayout) touchSettings.getParent();
        int index = parent.indexOfChild(touchSettings);
        parent.removeView(touchSettings);
        touchSettings = buildTouchSettings();
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT);
        parent.addView(touchSettings, index, params);
        refresh();
    }

    private void touchSlider(LinearLayout parent, int name, int unit, float value, float min, float max,
            float step, Consumer<Float> change) {
        TextView label = label(sliderText(name, unit, value), 15, LauncherScreen.CREAM);
        label.setLabelFor(View.generateViewId());
        add(parent, label, 14);
        SeekBar seek = new SeekBar(activity);
        seek.setId(label.getLabelFor());
        seek.setContentDescription(text(name));
        seek.setMax(Math.round((max - min) / step));
        seek.setProgress(Math.round((value - min) / step));
        seek.setMinimumHeight(dp(48));
        ColorStateList accent = ColorStateList.valueOf(LauncherScreen.GOLD);
        seek.setProgressTintList(accent);
        seek.setThumbTintList(accent);
        seek.setProgressBackgroundTintList(ColorStateList.valueOf(BORDER));
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean fromUser) {
                float next = min + step * progress;
                setText(label, sliderText(name, unit, next));
                if (fromUser) {
                    change.accept(next);
                    touchChanged.run();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {}
        });
        add(parent, seek, 0);
    }

    private String sliderText(int name, int unit, float value) {
        String amount = unit == R.string.game_percent ? text(unit, Math.round(value * 100)) : text(unit, value);
        return text(R.string.game_option_value, text(name), amount);
    }

    private void touchToggle(LinearLayout parent, int name, boolean checked, Consumer<Boolean> change) {
        CheckBox check = new CheckBox(activity);
        check.setText(text(name));
        check.setTextColor(LauncherScreen.CREAM);
        check.setButtonTintList(ColorStateList.valueOf(LauncherScreen.GOLD));
        check.setMinHeight(dp(48));
        check.setChecked(checked);
        check.setOnCheckedChangeListener((view, value) -> {
            change.accept(value);
            touchChanged.run();
        });
        add(parent, check, 4);
    }

    private void editTouchLayout() {
        new TouchLayoutEditor(activity, labels, () -> {
            touchPreview.reloadSettings();
            touchChanged.run();
        }).show();
    }

    private void refresh() {
        if (controller == null) return;
        List<AndroidController.Device> devices = controller.devices();
        AndroidController.Device selected = null;
        for (AndroidController.Device device : devices) {
            if (device.id == deviceId) selected = device;
        }
        if (selected == null) {
            if (mappingVisible) showError(R.string.controller_disconnected);
            testing = false;
            draggingDeviceId = -1;
            resetNavigation();
            selected = devices.isEmpty() ? null : devices.get(0);
            deviceId = selected == null ? -1 : selected.id;
        }
        boolean connected = selected != null;
        boolean mapping = controller.isMapping();
        boolean touch = (!connected || touchSelected) && !mapping;
        if (touch) testing = false;
        mappingVisible = mapping;
        AndroidController.Control target = controller.mappingControl();
        AndroidController.Snapshot snapshot = connected ? controller.snapshot(deviceId) : null;
        setText(deviceName, touch ? text(R.string.launcher_touch_title)
                : connected ? selected.name : text(R.string.controller_waiting));
        chooseDevice.setVisibility(!devices.isEmpty() && !mapping && !testing ? View.VISIBLE : View.GONE);
        int statusText = R.string.controller_connection_help;
        if (connected) {
            if (controller.isCustom(deviceId)) statusText = R.string.controller_custom_active;
            else statusText = selected.automatic ? R.string.controller_automatic_active
                    : R.string.controller_manual_required;
        }
        if (touch) statusText = connected ? R.string.controller_touch_selected : R.string.controller_touch_status;
        preview.update(selected, snapshot, target);
        preview.setVisibility(touch ? View.GONE : View.VISIBLE);
        touchPreviewFrame.setVisibility(touch ? View.VISIBLE : View.GONE);
        touchSettings.setVisibility(touch ? View.VISIBLE : View.GONE);
        setText(status, testing ? text(R.string.controller_test_exit, inputName(CIRCLE)) : text(statusText));
        setText(testInput, text(testing ? R.string.controller_finish_test : R.string.controller_test));
        testInput.setVisibility(connected && !touch && !mapping ? View.VISIBLE : View.GONE);
        setText(activityLabel, connected && !touch ? activeControls(snapshot) : "");
        activityLabel.setVisibility(connected && !touch ? View.VISIBLE : View.GONE);
        settings.setVisibility(connected && !touch && !mapping && !testing ? View.VISIBLE : View.GONE);
        wizard.setVisibility(mapping ? View.VISIBLE : View.GONE);
        if (connected && !mapping && !testing) {
            automatic.setEnabled(controller.isCustom(deviceId));
            if (draggingDeviceId < 0) {
                int progress = Math.round(controller.deadzone(deviceId) * 100);
                deadzone.setProgress(progress);
                setText(deadzoneValue, text(R.string.controller_deadzone_value, progress));
            }
        }
        if (mapping) {
            int index = target == null ? CONTROLS.length : target.ordinal();
            setText(step, target == null ? text(R.string.controller_mapping_done)
                    : text(R.string.controller_mapping_step, index + 1, CONTROLS.length));
            setText(instruction, target == null ? text(R.string.controller_save_help)
                    : text(controller.waitingForRelease() ? R.string.controller_release
                            : index >= AndroidController.Control.LEFT_X.ordinal()
                                    ? R.string.controller_move_input : R.string.controller_press_input,
                            inputName(target)));
            previous.setEnabled(index > 0);
            skip.setEnabled(index > 0 && target != null);
            skip.setVisibility(target == null ? View.GONE : View.VISIBLE);
            save.setVisibility(target == null ? View.VISIBLE : View.GONE);
        }
    }

    private void navigate(int id, long time) {
        if (testing && id != deviceId) return;
        if (navigationDevice != id) {
            resetNavigation();
            navigationDevice = id;
        }
        AndroidController.Snapshot state = controller.snapshot(id);
        int pressed = state.buttons & ~navigationButtons;
        int released = navigationButtons & ~state.buttons;
        navigationButtons = state.buttons;
        if (testing) {
            if ((pressed & CIRCLE.mask) != 0) testBackDown = time;
            if ((released & CIRCLE.mask) != 0 && testBackDown >= 0) {
                if (time - testBackDown >= TEST_BACK_HOLD_MS) setTesting(false);
                testBackDown = -1;
            }
            return;
        }
        if ((released & CIRCLE.mask) != 0) {
            goBack();
            return;
        }
        View focused = dialog.getCurrentFocus();
        if ((released & CROSS.mask) != 0) {
            if (focused == null) back.requestFocusFromTouch();
            else if (focused.isEnabled() && focused.isClickable()) focused.performClick();
            return;
        }
        int directions = state.buttons & (UP.mask | DOWN.mask | LEFT.mask | RIGHT.mask);
        if (directions == 0 && Math.max(Math.abs(state.lx), Math.abs(state.ly)) < .30f) {
            directionHeld = false;
        }
        if (directionHeld) return;
        int direction = focusDirection(directions, state.lx, state.ly);
        if (direction == 0) return;
        directionHeld = true;
        if (focused == deadzone && (direction == View.FOCUS_LEFT || direction == View.FOCUS_RIGHT)) {
            int progress = deadzone.getProgress() + (direction == View.FOCUS_LEFT ? -5 : 5);
            saveDeadzone(deviceId, Math.max(0, Math.min(MAX_DEADZONE_PERCENT, progress)));
            return;
        }
        View next = focused == null ? back : focused.focusSearch(direction);
        if (next != null) next.requestFocusFromTouch();
    }

    private static int focusDirection(int buttons, float x, float y) {
        if ((buttons & UP.mask) != 0) return View.FOCUS_UP;
        if ((buttons & DOWN.mask) != 0) return View.FOCUS_DOWN;
        if ((buttons & LEFT.mask) != 0) return View.FOCUS_LEFT;
        if ((buttons & RIGHT.mask) != 0) return View.FOCUS_RIGHT;
        if (Math.abs(x) > Math.abs(y) && Math.abs(x) >= .65f) return x < 0 ? View.FOCUS_LEFT : View.FOCUS_RIGHT;
        if (Math.abs(y) >= .65f) return y < 0 ? View.FOCUS_UP : View.FOCUS_DOWN;
        return 0;
    }

    private void resetNavigation() {
        navigationDevice = -1;
        navigationButtons = 0;
        directionHeld = false;
        testBackDown = -1;
    }

    private void setTesting(boolean enabled) {
        testing = enabled;
        resetNavigation();
        refresh();
    }

    private String activeControls(AndroidController.Snapshot snapshot) {
        if (snapshot == null) return text(R.string.controller_test_hint);
        ArrayList<String> active = new ArrayList<>();
        for (AndroidController.Control input : CONTROLS) {
            boolean pressed = (snapshot.buttons & input.mask) != 0
                    || (input == AndroidController.Control.L2 && snapshot.leftTrigger > .05f)
                    || (input == AndroidController.Control.R2 && snapshot.rightTrigger > .05f);
            if (pressed) active.add(inputName(input));
        }
        if (Math.abs(snapshot.lx) > .05f || Math.abs(snapshot.ly) > .05f) active.add(text(R.string.controller_left_stick));
        if (Math.abs(snapshot.rx) > .05f || Math.abs(snapshot.ry) > .05f) active.add(text(R.string.controller_right_stick));
        return active.isEmpty() ? text(R.string.controller_test_hint)
                : text(R.string.controller_active_inputs, String.join(" · ", active));
    }

    private String inputName(AndroidController.Control input) {
        return preview.inputName(input, controlNames[input.ordinal()], playStationNames);
    }

    private void chooseDevice() {
        List<AndroidController.Device> devices = controller.devices();
        String[] names = new String[devices.size() + 1];
        int selected = touchSelected ? devices.size() : -1;
        for (int i = 0; i < devices.size(); i++) {
            AndroidController.Device device = devices.get(i);
            names[i] = device.name;
            if (device.id == deviceId && !touchSelected) selected = i;
        }
        names[devices.size()] = text(R.string.launcher_touch_title);
        new AlertDialog.Builder(activity).setTitle(text(R.string.controller_choose))
                .setSingleChoiceItems(names, selected, (picker, which) -> {
                    touchSelected = which == devices.size();
                    if (!touchSelected) deviceId = devices.get(which).id;
                    clearError();
                    picker.dismiss();
                    refresh();
                }).setNegativeButton(text(R.string.game_close), null).show();
    }

    private void saveDeadzone(int id, int progress) {
        if (id < 0 || controller == null) return;
        if (controller.setDeadzone(id, progress / 100f)) clearError();
        else showError(R.string.controller_save_failed);
        refresh();
    }

    private void confirmReset() {
        int id = deviceId;
        new AlertDialog.Builder(activity).setTitle(text(R.string.controller_restore))
                .setMessage(text(R.string.controller_restore_help))
                .setNegativeButton(text(R.string.game_close), null)
                .setPositiveButton(text(R.string.controller_restore), (ignored, which) -> {
                    if (controller.resetMapping(id)) clearError();
                    else showError(R.string.controller_save_failed);
                    refresh();
                }).show();
    }

    private void showTouchHelp() {
        new AlertDialog.Builder(activity).setTitle(text(R.string.launcher_touch_title))
                .setMessage(text(R.string.launcher_touch_help))
                .setPositiveButton(text(R.string.game_close), null).show();
    }

    private void goBack() {
        if (testing) {
            setTesting(false);
        } else if (controller != null && controller.isMapping()) {
            controller.cancelMapping();
            clearError();
        } else dismiss();
    }

    private void showError(int resource) {
        setText(error, text(resource));
        error.setVisibility(View.VISIBLE);
    }

    private void clearError() {
        error.setVisibility(View.GONE);
    }

    private LinearLayout vertical() {
        LinearLayout result = new LinearLayout(activity);
        result.setOrientation(LinearLayout.VERTICAL);
        return result;
    }

    private LinearLayout panel() {
        LinearLayout panel = vertical();
        panel.setBackground(LauncherScreen.panel(activity));
        panel.setPadding(dp(14), dp(12), dp(14), dp(14));
        return panel;
    }

    private Button button(LinearLayout parent, int resource, boolean prominent, Runnable click) {
        Button button = LauncherScreen.action(activity, text(resource), 0);
        LauncherScreen.styleAction(button, prominent);
        button.setOnClickListener(ignored -> click.run());
        add(parent, button, 8);
        return button;
    }

    private TextView label(String value, int size, int color) {
        TextView view = new TextView(activity);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    private static void setText(TextView view, String value) {
        if (!value.contentEquals(view.getText())) view.setText(value);
    }

    private void add(LinearLayout parent, View child, int margin) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT);
        params.topMargin = dp(margin);
        parent.addView(child, params);
    }

    private int dp(int value) { return LauncherScreen.dp(activity, value); }
    private String text(int resource, Object... values) { return labels.getString(resource, values); }
}
