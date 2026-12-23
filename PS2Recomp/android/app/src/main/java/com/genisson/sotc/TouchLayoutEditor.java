package com.genisson.sotc;

import static android.view.ViewGroup.LayoutParams.MATCH_PARENT;
import static android.view.ViewGroup.LayoutParams.WRAP_CONTENT;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * Full-screen layout editor for the touch controls, opened from the launcher.
 * It shows the controls over game scenery in landscape, exactly as the HUD
 * lays them out, so the player can drag, pinch or step each button's size.
 */
final class TouchLayoutEditor {
    private static final float SIZE_STEP = .1f;

    private final Activity activity;
    private final Context labels;
    private final Runnable finished;
    private Dialog dialog;
    private TouchControlsView controls;
    private TextView selection;
    private Button smaller;
    private Button larger;
    private int previousOrientation;

    TouchLayoutEditor(Activity activity, Context labels, Runnable finished) {
        this.activity = activity;
        this.labels = labels;
        this.finished = finished;
    }

    void show() {
        previousOrientation = activity.getRequestedOrientation();
        activity.setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        dialog = new Dialog(activity, android.R.style.Theme_Material_NoActionBar_Fullscreen);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(build());
        dialog.setOnDismissListener(ignored -> {
            controls.setEditing(false);
            activity.setRequestedOrientation(previousOrientation);
            finished.run();
        });
        dialog.show();
        Window window = dialog.getWindow();
        window.setLayout(MATCH_PARENT, MATCH_PARENT);
        if (Build.VERSION.SDK_INT >= 28) {
            window.getAttributes().layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        }
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController bars = window.getInsetsController();
            if (bars != null) {
                bars.hide(WindowInsets.Type.systemBars());
                bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        }
    }

    private View build() {
        FrameLayout root = new FrameLayout(activity);
        ImageView scenery = new ImageView(activity);
        scenery.setImageResource(R.drawable.launcher_landscape);
        scenery.setScaleType(ImageView.ScaleType.CENTER_CROP);
        scenery.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        root.addView(scenery, new FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT));

        LinearLayout bar = new LinearLayout(activity);
        controls = new TouchControlsView(labels, TouchControlsView.preferences(activity));
        controls.setListener(new TouchControlsView.Listener() {
            @Override public void onInput(int buttons, float mx, float my, float cx, float cy) {}
            @Override public void onMenu() { dismiss(); }
        });
        controls.setEditorListener(this::refresh);
        controls.setEditing(true);
        controls.setEditorFinishHint(false); // The bar has its own finish button.
        root.addView(controls, new FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT));
        controls.setOnApplyWindowInsetsListener((view, insets) -> {
            controls.setSafeBounds(GameWindowInsets.safeBounds(view.getWidth(), view.getHeight(), insets, true));
            return insets;
        });
        controls.addOnLayoutChangeListener((view, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> {
            WindowInsets insets = view.getRootWindowInsets();
            controls.setSafeBounds(GameWindowInsets.safeBounds(right - left, bottom - top, insets, true));
            // Below the hint and above the default action buttons, clear of the stick.
            bar.setTranslationY((bottom - top) * .46f - bar.getHeight() / 2f);
        });

        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(10), dp(6), dp(10), dp(6));
        GradientDrawable glass = new GradientDrawable();
        glass.setColor(0x8c000000);
        glass.setStroke(dp(1), 0x66ffffff);
        glass.setCornerRadius(dp(24));
        bar.setBackground(glass);
        smaller = pill("−", () -> step(-SIZE_STEP));
        smaller.setContentDescription(text(R.string.touch_editor_smaller));
        bar.addView(smaller);
        selection = new TextView(activity);
        selection.setTextColor(0xffffffff);
        selection.setTextSize(15);
        selection.setGravity(Gravity.CENTER);
        selection.setPadding(dp(10), 0, dp(10), 0);
        selection.setMinWidth(dp(150));
        selection.setMaxWidth(dp(210));
        selection.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        bar.addView(selection);
        larger = pill("+", () -> step(SIZE_STEP));
        larger.setContentDescription(text(R.string.touch_editor_larger));
        bar.addView(larger);
        bar.addView(pill(text(R.string.touch_editor_reset), () -> controls.resetLayout()));
        bar.addView(pill(text(R.string.touch_editor_done), this::dismiss));
        FrameLayout.LayoutParams barPlace = new FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        root.addView(bar, barPlace);
        refresh();
        return root;
    }

    private void step(float amount) {
        if (!controls.hasSelection()) return;
        controls.setSelectedSize(Math.round((controls.selectedSize() + amount) * 10) / 10f);
    }

    private void refresh() {
        if (selection == null) return;
        boolean any = controls.hasSelection();
        selection.setText(any ? text(R.string.game_option_value, controls.selectedName(),
                text(R.string.game_percent, Math.round(controls.selectedSize() * 100)))
                : text(R.string.touch_editor_pick));
        smaller.setEnabled(any && controls.selectedSize() > .65f);
        larger.setEnabled(any && controls.selectedSize() < 1.75f);
        smaller.setAlpha(smaller.isEnabled() ? 1 : .4f);
        larger.setAlpha(larger.isEnabled() ? 1 : .4f);
    }

    private Button pill(String label, Runnable click) {
        Button button = new Button(activity);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextSize(15);
        button.setTextColor(0xffffffff);
        button.setMinWidth(dp(48));
        button.setMinimumWidth(dp(48));
        button.setMinHeight(dp(44));
        button.setMinimumHeight(dp(44));
        button.setPadding(dp(12), 0, dp(12), 0);
        GradientDrawable outline = new GradientDrawable();
        outline.setColor(0x26ffffff);
        outline.setStroke(dp(1), 0xccffffff);
        outline.setCornerRadius(dp(22));
        button.setBackground(outline);
        button.setStateListAnimator(null);
        button.setOnClickListener(ignored -> click.run());
        LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT);
        place.setMarginStart(dp(4));
        place.setMarginEnd(dp(4));
        button.setLayoutParams(place);
        return button;
    }

    void dismiss() {
        if (dialog != null && dialog.isShowing()) dialog.dismiss();
    }

    private int dp(int value) { return LauncherScreen.dp(activity, value); }
    private String text(int resource, Object... values) { return labels.getString(resource, values); }
}
