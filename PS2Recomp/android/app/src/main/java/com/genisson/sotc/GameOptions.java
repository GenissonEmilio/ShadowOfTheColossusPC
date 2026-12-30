package com.genisson.sotc;

import static com.genisson.sotc.GameOptions.Option.*;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Bundle;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

final class GameOptions {
    static final int FXAA = 1;
    static final int FRAME_GENERATION = 1 << 1;
    static final int FSR = 1 << 2;
    static final int SAVE_STATES = 1 << 3;
    private static final int VSYNC_CONTROL = 1 << 4;
    static final int TEXTURE_LIMIT_SHIFT = 8;

    // Native index order lives in ps2_android_runtime.cpp. Preference keys
    // are the names instead of the indices so settings survive additions.
    enum Option {
        PRESET, RENDER_SCALE, ANTI_ALIASING, TEXTURE_FILTER, MODEL_DETAIL, EFFECT_DETAIL,
        FRAME_GENERATION, CAP_30, SHOW_FPS, VOLUME, SCREEN_MODE, VSYNC, UPSCALE_FSR,
        BLOOM, BLOOM_STRENGTH, BLOOM_ROUNDS, BLOOM_SPREAD, VERTEX_FOG, FOG_AMOUNT, DEPTH_FOG,
        GLOW, DEPTH_OF_FIELD, SHADOWS, PARTICLES, SCREEN_BLUR, FEEDBACK, REFLECTIONS, REFRACTION
    }

    record Effect(int label, Option option, int unit, float min, float max, float step, float initial) {
        Effect(int label, Option option) { this(label, option, 0, 0, 0, 0, 0); }

        boolean toggle() { return step == 0; }

        String amount(Context labels, float value) {
            return unit == 0 ? Integer.toString(Math.round(value)) : labels.getString(unit, value);
        }
    }

    static final List<Effect> EFFECTS = List.of(
            new Effect(R.string.game_bloom, BLOOM),
            new Effect(R.string.game_bloom_strength, BLOOM_STRENGTH, R.string.game_times, 0, 2, .02f, 1),
            new Effect(R.string.game_bloom_rounds, BLOOM_ROUNDS, 0, 1, 6, 1, 1),
            new Effect(R.string.game_bloom_spread, BLOOM_SPREAD, R.string.game_times, 0, 4, .1f, 1),
            new Effect(R.string.game_vertex_fog, VERTEX_FOG),
            new Effect(R.string.game_fog_amount, FOG_AMOUNT, R.string.game_times, 0, 2, .05f, .55f),
            new Effect(R.string.game_depth_fog, DEPTH_FOG),
            new Effect(R.string.game_glow, GLOW),
            new Effect(R.string.game_dof, DEPTH_OF_FIELD),
            new Effect(R.string.game_shadows, SHADOWS),
            new Effect(R.string.game_particles, PARTICLES),
            new Effect(R.string.game_screen_blur, SCREEN_BLUR),
            new Effect(R.string.game_feedback, FEEDBACK),
            new Effect(R.string.game_reflections, REFLECTIONS),
            new Effect(R.string.game_refraction, REFRACTION));

    private static final Option[] OPTIONS = Option.values();
    private static final Option[] PRESET_OPTIONS = {
        Option.RENDER_SCALE, Option.ANTI_ALIASING, Option.TEXTURE_FILTER,
        Option.MODEL_DETAIL, Option.EFFECT_DETAIL
    };

    private final Context context;
    private final boolean supported;
    private final boolean reportsRenderer;

    GameOptions(Context context, boolean reportsRenderer) {
        this.context = context;
        this.reportsRenderer = reportsRenderer;
        boolean applied = false;
        try {
            NativeGameActivity.nativeApplyOptions(requested(context));
            applied = true;
        } catch (UnsatisfiedLinkError legacyRunner) {
            // Older portable runners still launch without the native options API.
        }
        supported = applied;
    }

    boolean supported() {
        return supported;
    }

    float[] values() {
        if (!supported) return null;
        float[] values = NativeGameActivity.nativeOptionValues();
        return values != null && values.length == OPTIONS.length ? values : null;
    }

    int capabilities() {
        return supported ? NativeGameActivity.nativeOptionCapabilities() : 0;
    }

    boolean available(Option option, int capabilities) {
        return switch (option) {
            case ANTI_ALIASING -> (capabilities & FXAA) != 0;
            case UPSCALE_FSR -> (capabilities & FSR) != 0;
            case FRAME_GENERATION -> (capabilities & FRAME_GENERATION) != 0;
            case VSYNC -> !reportsRenderer || (capabilities & VSYNC_CONTROL) != 0;
            default -> true;
        };
    }

    void set(Option option, float value) {
        if (!supported || !available(option, capabilities())) return;
        float[] changed = emptyOptions();
        changed[option.ordinal()] = value;
        NativeGameActivity.nativeApplyOptions(changed);
        store(context, option, value);
    }

    static float[] requested(Context context) {
        Bundle settings = context.getContentResolver().call(settingsUri(context), "read", null, null);
        return settings.getFloatArray("options");
    }

    static void store(Context context, Option option, float value) {
        Bundle setting = new Bundle();
        setting.putFloat("value", value);
        context.getContentResolver().call(settingsUri(context), "write", option.name(), setting);
    }

    static FpsPosition fpsPosition(Context context) {
        Bundle settings = context.getContentResolver().call(settingsUri(context), "read", null, null);
        return FpsPosition.named(settings.getString("fpsPosition"));
    }

    static void storeFpsPosition(Context context, FpsPosition position) {
        context.getContentResolver().call(settingsUri(context), "write-fps-position", position.name(), null);
    }

    private static Uri settingsUri(Context context) {
        return Uri.parse("content://" + context.getPackageName() + ".game-options");
    }

    static float[] readPreferences(SharedPreferences preferences) {
        float[] values = emptyOptions();
        Map<String, ?> stored = preferences.getAll();
        for (Option option : OPTIONS) {
            if (stored.get(option.name()) instanceof Float value) values[option.ordinal()] = value;
        }
        return values;
    }

    static void writePreference(SharedPreferences preferences, Option option, float value) {
        SharedPreferences.Editor edit = preferences.edit();
        if (Float.isFinite(value)) edit.putFloat(option.name(), value);
        else edit.remove(option.name());
        if (option == Option.PRESET && Float.isFinite(value)) {
            for (Option override : PRESET_OPTIONS) {
                edit.remove(override.name());
            }
        }
        edit.apply();
    }

    // Frame generation is stored as the frames shown for each one drawn: 0 off,
    // 2, 3 or 4. Up to v1.2.45 it was a switch, whose 1 is 2x.
    static int generationLevel(float stored) {
        int factor = Math.round(stored);
        return factor <= 0 ? 0 : Math.max(1, Math.min(3, factor - 1));
    }

    static float generationValue(int level) {
        return level == 0 ? 0 : level + 1;
    }

    private static float[] emptyOptions() {
        float[] values = new float[OPTIONS.length];
        Arrays.fill(values, Float.NaN);
        return values;
    }
}
