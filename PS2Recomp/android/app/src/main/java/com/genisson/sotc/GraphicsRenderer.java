package com.genisson.sotc;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;

final class GraphicsRenderer {
    static final String EXTRA_RENDERER = "graphics_renderer";
    static final int AUTOMATIC = 0;
    static final int OPENGL_ES = 1;
    static final int VULKAN = 2;

    private GraphicsRenderer() {}

    static int validated(int value) {
        if (!BuildConfig.EXPERIMENTAL_VULKAN) return OPENGL_ES;
        return value >= AUTOMATIC && value <= VULKAN ? value : AUTOMATIC;
    }

    static int requested(Context context) {
        return validated(settings(context).getInt(EXTRA_RENDERER, AUTOMATIC));
    }

    static void request(Context context, int value) {
        settings(context).edit().putInt(EXTRA_RENDERER, validated(value)).apply();
    }

    static boolean deviceAdvertisesVulkan(Context context) {
        return context.getPackageManager().hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION);
    }

    private static SharedPreferences settings(Context context) {
        return context.getSharedPreferences("sotc-graphics-renderer", Context.MODE_PRIVATE);
    }
}
