package com.genisson.sotc;

import android.accessibilityservice.AccessibilityService;
import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.Context;
import android.graphics.Rect;
import android.os.SystemClock;
import android.text.TextUtils;
import android.view.accessibility.AccessibilityNodeInfo;
import java.util.function.Predicate;

final class LauncherSettingsInstrumentation {
    private static final int CLICK = AccessibilityNodeInfo.ACTION_CLICK;
    private static final int SCROLL_DOWN = AccessibilityNodeInfo.ACTION_SCROLL_FORWARD;
    private static final int SCROLL_UP = AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD;

    static void verify(Instrumentation test, Activity launcher) {
        Context labels = LauncherLanguage.localized(launcher);
        UiAutomation ui = test.getUiAutomation();
        String settings = labels.getString(R.string.launcher_settings);
        String graphics = labels.getString(R.string.launcher_graphics);
        String effects = labels.getString(R.string.game_effects);
        String[] renderers = labels.getResources().getStringArray(R.array.game_renderers);
        int saved = GraphicsRenderer.requested(launcher);
        try {
            click(ui, settings);
            reveal(ui, settings, AccessibilityNodeInfo::isHeading);
            reveal(ui, graphics, AccessibilityNodeInfo::isHeading);
            if (BuildConfig.EXPERIMENTAL_VULKAN) {
                for (String renderer : renderers) reveal(ui, renderer, AccessibilityNodeInfo::isClickable);
                reveal(ui, renderers[saved], AccessibilityNodeInfo::isSelected);

                int next = saved == GraphicsRenderer.VULKAN ? GraphicsRenderer.OPENGL_ES : GraphicsRenderer.VULKAN;
                click(ui, renderers[next]);
                reveal(ui, renderers[next], AccessibilityNodeInfo::isSelected);
                check(GraphicsRenderer.requested(launcher) == next, "renderer changed visually without saving");
                if (next == GraphicsRenderer.VULKAN) {
                    int note = GraphicsRenderer.deviceAdvertisesVulkan(launcher)
                            ? R.string.launcher_renderer_vulkan_experimental : R.string.launcher_renderer_vulkan_unavailable;
                    reveal(ui, labels.getString(note), node -> true);
                }
            } else {
                reveal(ui, labels.getString(R.string.game_renderer_gles_status), node -> true);
            }

            click(ui, effects);
            reveal(ui, effects, AccessibilityNodeInfo::isHeading);
            check(ui.performGlobalAction(AccessibilityService.GLOBAL_ACTION_BACK), "system Back did not run");
            reveal(ui, settings, AccessibilityNodeInfo::isHeading);
            click(ui, labels.getString(R.string.game_menu_back));
            reveal(ui, settings, AccessibilityNodeInfo::isClickable);
        } finally {
            if (BuildConfig.EXPERIMENTAL_VULKAN) {
                test.runOnMainSync(() -> GraphicsRenderer.request(launcher, saved));
            }
        }
    }

    private static void click(UiAutomation ui, String label) {
        AccessibilityNodeInfo button = reveal(ui, label, AccessibilityNodeInfo::isClickable);
        check(button.performAction(CLICK), "could not click " + label);
    }

    private static AccessibilityNodeInfo reveal(UiAutomation ui, String label,
            Predicate<AccessibilityNodeInfo> matchesRole) {
        long timeout = SystemClock.uptimeMillis() + 5000;
        // The fixed dialog header can become visible before the scroll body lays out.
        long scrollAfter = SystemClock.uptimeMillis() + 350;
        int direction = SCROLL_DOWN;
        AccessibilityNodeInfo root = null;
        do {
            root = ui.getRootInActiveWindow();
            if (root != null) {
                AccessibilityNodeInfo clipped = null;
                for (AccessibilityNodeInfo item : root.findAccessibilityNodeInfosByText(label)) {
                    if (!matchesRole.test(item) || !matchesLabel(label, item)) continue;
                    if (item.isVisibleToUser()) return item;
                    clipped = item;
                }
                if (SystemClock.uptimeMillis() >= scrollAfter) {
                    if (clipped == null || !clipped.performAction(
                            AccessibilityNodeInfo.AccessibilityAction.ACTION_SHOW_ON_SCREEN.getId())) {
                        AccessibilityNodeInfo scroll = findScroll(root);
                        if (scroll != null && !scroll.performAction(direction)) {
                            direction = direction == SCROLL_DOWN ? SCROLL_UP : SCROLL_DOWN;
                        }
                    }
                    // Inspect the new viewport before submitting another smooth scroll.
                    scrollAfter = SystemClock.uptimeMillis() + 350;
                }
            }
            SystemClock.sleep(100);
        } while (SystemClock.uptimeMillis() < timeout);
        throw new AssertionError("could not find visible settings item " + label + describe(root, label));
    }

    private static boolean matchesLabel(String label, AccessibilityNodeInfo item) {
        return TextUtils.equals(label, item.getText()) || TextUtils.equals(label, item.getContentDescription());
    }

    private static String describe(AccessibilityNodeInfo root, String label) {
        if (root == null) return " (no active window)";
        Rect bounds = new Rect();
        AccessibilityNodeInfo scroll = findScroll(root);
        String viewport = "none";
        if (scroll != null) {
            scroll.getBoundsInScreen(bounds);
            viewport = bounds.toShortString();
        }
        StringBuilder details = new StringBuilder(" (scroll bounds ").append(viewport);
        for (AccessibilityNodeInfo item : root.findAccessibilityNodeInfosByText(label)) {
            if (!matchesLabel(label, item)) continue;
            item.getBoundsInScreen(bounds);
            details.append(", exact match bounds ").append(bounds.toShortString())
                    .append(", visible ").append(item.isVisibleToUser())
                    .append(", heading ").append(item.isHeading())
                    .append(", selected ").append(item.isSelected());
        }
        return details.append(')').toString();
    }

    private static AccessibilityNodeInfo findScroll(AccessibilityNodeInfo node) {
        if (node.isScrollable()) return node;
        for (int i = 0; i < node.getChildCount(); ++i) {
            AccessibilityNodeInfo child = node.getChild(i);
            if (child == null) continue;
            AccessibilityNodeInfo scroll = findScroll(child);
            if (scroll != null) return scroll;
        }
        return null;
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
