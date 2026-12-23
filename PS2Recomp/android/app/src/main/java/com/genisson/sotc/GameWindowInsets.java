package com.genisson.sotc;

import android.graphics.Insets;
import android.graphics.Rect;
import android.os.Build;
import android.view.DisplayCutout;
import android.view.WindowInsets;

final class GameWindowInsets {
    private GameWindowInsets() {}

    static Rect safeBounds(int width, int height, WindowInsets insets) {
        return safeBounds(width, height, insets, false);
    }

    static Rect safeBounds(int width, int height, WindowInsets insets, boolean reserveHiddenBars) {
        if (insets == null) return new Rect(0, 0, width, height);
        if (Build.VERSION.SDK_INT >= 30) {
            Insets safe = insets.getInsets(WindowInsets.Type.systemBars()
                    | WindowInsets.Type.displayCutout() | WindowInsets.Type.mandatorySystemGestures());
            if (reserveHiddenBars) {
                safe = Insets.max(safe, insets.getInsetsIgnoringVisibility(WindowInsets.Type.systemBars()));
            }
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout != null) safe = Insets.max(safe, cutout.getWaterfallInsets());
            return insetBounds(width, height, safe.left, safe.top, safe.right, safe.bottom);
        }

        int left = insets.getSystemWindowInsetLeft();
        int top = insets.getSystemWindowInsetTop();
        int right = insets.getSystemWindowInsetRight();
        int bottom = insets.getSystemWindowInsetBottom();
        if (reserveHiddenBars) {
            left = Math.max(left, insets.getStableInsetLeft());
            top = Math.max(top, insets.getStableInsetTop());
            right = Math.max(right, insets.getStableInsetRight());
            bottom = Math.max(bottom, insets.getStableInsetBottom());
        }
        DisplayCutout cutout = insets.getDisplayCutout();
        if (cutout != null) {
            left = Math.max(left, cutout.getSafeInsetLeft());
            top = Math.max(top, cutout.getSafeInsetTop());
            right = Math.max(right, cutout.getSafeInsetRight());
            bottom = Math.max(bottom, cutout.getSafeInsetBottom());
        }
        if (Build.VERSION.SDK_INT >= 29) {
            Insets gestures = insets.getMandatorySystemGestureInsets();
            left = Math.max(left, gestures.left);
            top = Math.max(top, gestures.top);
            right = Math.max(right, gestures.right);
            bottom = Math.max(bottom, gestures.bottom);
        }
        return insetBounds(width, height, left, top, right, bottom);
    }

    private static Rect insetBounds(int width, int height, int left, int top, int right, int bottom) {
        int safeLeft = Math.min(width, left);
        int safeTop = Math.min(height, top);
        return new Rect(safeLeft, safeTop, Math.max(safeLeft, width - right),
                Math.max(safeTop, height - bottom));
    }
}
