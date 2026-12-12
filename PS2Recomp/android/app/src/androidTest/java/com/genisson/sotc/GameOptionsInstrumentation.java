package com.genisson.sotc;

import static com.genisson.sotc.GameOptions.Option.*;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import java.util.Arrays;

final class GameOptionsInstrumentation {
    static void verify(Context context) {
        SharedPreferences production = context.getSharedPreferences("sotc-game-options", Context.MODE_PRIVATE);
        check(Arrays.equals(GameOptions.requested(context), GameOptions.readPreferences(production)),
                "launcher and game do not share the stored graphics options");

        SharedPreferences test = context.getSharedPreferences("sotc-game-options-instrumentation", Context.MODE_PRIVATE);
        try {
            check(test.edit().clear().commit(), "could not initialize graphics test preferences");
            Context isolated = new ContextWrapper(context) {
                @Override public SharedPreferences getSharedPreferences(String name, int mode) { return test; }
            };
            int defaultRenderer = BuildConfig.EXPERIMENTAL_VULKAN
                    ? GraphicsRenderer.AUTOMATIC : GraphicsRenderer.OPENGL_ES;
            int requestedRenderer = BuildConfig.EXPERIMENTAL_VULKAN
                    ? GraphicsRenderer.VULKAN : GraphicsRenderer.OPENGL_ES;
            check(GraphicsRenderer.requested(isolated) == defaultRenderer, "unexpected initial renderer");
            test.edit().putInt(GraphicsRenderer.EXTRA_RENDERER, GraphicsRenderer.VULKAN).apply();
            check(GraphicsRenderer.requested(isolated) == requestedRenderer, "stored Vulkan choice was not gated");
            check(GraphicsRenderer.validated(33) == defaultRenderer, "invalid renderer was not sanitized");

            test.edit().putFloat(RENDER_SCALE.name(), 3f).putFloat(ANTI_ALIASING.name(), 1f)
                    .putFloat(FRAME_GENERATION.name(), 1f).apply();
            float[] legacy = GameOptions.readPreferences(test);
            check(legacy.length == 28 && legacy[RENDER_SCALE.ordinal()] == 3f,
                    "pre-existing options or native option indices changed");
            GameOptions.writePreference(test, PRESET, 1f);
            GameOptions.writePreference(test, VSYNC, 0f);
            float[] settings = GameOptions.readPreferences(test);
            check(Float.isNaN(settings[RENDER_SCALE.ordinal()]) && Float.isNaN(settings[ANTI_ALIASING.ordinal()]),
                    "preset did not clear inherited overrides");
            check(settings[FRAME_GENERATION.ordinal()] == 1f && settings[VSYNC.ordinal()] == 0f,
                    "preset change removed presentation preferences");
            GameOptions.writePreference(test, VSYNC, Float.NaN);
            check(Float.isNaN(GameOptions.readPreferences(test)[VSYNC.ordinal()]),
                    "reset to default sent an explicit VSync value");
            GameOptions.writePreference(test, BLOOM_STRENGTH, 1.2f);
            GameOptions.writePreference(test, DEPTH_FOG, 0f);
            GameOptions.writePreference(test, VOLUME, 4f);
            GameOptions.writePreference(test, BLOOM_STRENGTH, Float.NaN);
            settings = GameOptions.readPreferences(test);
            check(Float.isNaN(settings[BLOOM_STRENGTH.ordinal()]) && settings[DEPTH_FOG.ordinal()] == 0f
                            && settings[VOLUME.ordinal()] == 4f,
                    "resetting a single effect removed another value or wrote an artificial default");
        } finally {
            test.edit().clear().commit();
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
