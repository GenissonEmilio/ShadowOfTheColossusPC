package com.genisson.sotc;

import android.graphics.Insets;
import android.graphics.Rect;
import android.os.Build;
import android.view.WindowInsets;

final class GameWindowInsetsInstrumentation {
    private GameWindowInsetsInstrumentation() {}

    static void verify() {
        check(new Rect(0, 0, 800, 400), GameWindowInsets.safeBounds(800, 400, null));
        if (Build.VERSION.SDK_INT >= 30) {
            int status = WindowInsets.Type.statusBars();
            int navigation = WindowInsets.Type.navigationBars();
            int caption = WindowInsets.Type.captionBar();
            WindowInsets insets = new WindowInsets.Builder()
                    .setInsets(status, Insets.of(0, 24, 0, 0))
                    .setInsets(WindowInsets.Type.displayCutout(), Insets.of(38, 0, 0, 0))
                    .setInsets(WindowInsets.Type.mandatorySystemGestures(), Insets.of(0, 0, 0, 16))
                    .setInsets(caption, Insets.of(0, 31, 0, 0))
                    .setInsetsIgnoringVisibility(navigation, Insets.of(0, 0, 32, 48))
                    .setVisible(status | caption, true)
                    .setVisible(navigation, false)
                    .build();
            check(new Rect(38, 31, 800, 384), GameWindowInsets.safeBounds(800, 400, insets));
            check(new Rect(38, 31, 768, 352), GameWindowInsets.safeBounds(800, 400, insets, true));
            check(new Rect(20, 22, 20, 22), GameWindowInsets.safeBounds(20, 22, insets));
        } else if (Build.VERSION.SDK_INT >= 29) {
            WindowInsets insets = new WindowInsets.Builder()
                    .setSystemWindowInsets(Insets.of(0, 24, 0, 0))
                    .setStableInsets(Insets.of(0, 24, 32, 48))
                    .setMandatorySystemGestureInsets(Insets.of(0, 0, 0, 16))
                    .build();
            check(new Rect(0, 24, 800, 384), GameWindowInsets.safeBounds(800, 400, insets));
            check(new Rect(0, 24, 768, 352), GameWindowInsets.safeBounds(800, 400, insets, true));
        }
    }

    private static void check(Rect expected, Rect actual) {
        if (!expected.equals(actual)) {
            throw new AssertionError("Expected safe bounds " + expected + " but got " + actual);
        }
    }
}
