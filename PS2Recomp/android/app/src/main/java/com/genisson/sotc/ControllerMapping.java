package com.genisson.sotc;

import java.util.Arrays;
import java.util.BitSet;
import java.util.Locale;

/** Platform-independent normalization and capture for Android controller events. */
final class ControllerMapping {
    static final int AXES = 64;
    static final int PROMPT_PLAYSTATION = 0;
    static final int PROMPT_XBOX = 1;
    static final float DEFAULT_DEADZONE = .18f;
    static final float MAX_DEADZONE = .9f;
    private static final float CAPTURE_THRESHOLD = .65f;
    private static final float RELEASE_THRESHOLD = .28f;

    static boolean isXiaomiSyntheticGamepad(String name, int vendorId, int productId, boolean external) {
        return !external && vendorId == 0x0666 && productId == 0x0888 && "uinput-xiaomi".equals(name);
    }

    static int promptStyle(int vendorId, String name) {
        if (vendorId == 0x054c || vendorId == 0x057e) return PROMPT_PLAYSTATION;
        if (vendorId == 0x045e) return PROMPT_XBOX;
        String model = name == null ? "" : name.toLowerCase(Locale.ROOT);
        if (model.contains("xbox") || model.contains("x-box") || model.contains("xinput")) return PROMPT_XBOX;
        if (model.contains("playstation") || model.contains("dualshock") || model.contains("dualsense")
                || model.contains("ps3 controller") || model.contains("ps4 controller")
                || model.contains("ps5 controller") || model.contains("sony") || model.contains("nintendo")
                || model.contains("joy-con")) return PROMPT_PLAYSTATION;
        return PROMPT_XBOX;
    }

    static boolean promptStickActivity(float previousX, float previousY, float x, float y) {
        // Activate above normal drift. Small motion on an already-held stick
        // must not steal the prompts back from a different input device.
        float threshold = .25f * .25f;
        if (!(x * x + y * y > threshold)) return false;
        float dx = x - previousX, dy = y - previousY;
        return previousX * previousX + previousY * previousY <= threshold || dx * dx + dy * dy > threshold;
    }

    record Range(float min, float max, float flat, boolean trigger, boolean midpoint) {
        Range(float min, float max, float flat, boolean trigger) { this(min, max, flat, trigger, false); }

        boolean bipolar() { return midpoint || (min < 0 && max > 0); }

        float centered(float sample) {
            if (!Float.isFinite(sample) || !(max > min)) return 0;
            float zero = midpoint ? min + (max - min) / 2 : bipolar() ? 0 : min;
            float delta = sample - zero;
            if (Math.abs(delta) <= flat) return 0;
            return delta < 0 ? Math.max(-1, delta / (zero - min)) : Math.min(1, delta / (max - zero));
        }

        float rest() { return 0; }
    }

    /** Trigger values use a zero rest even when the driver reports a signed range. */
    static float triggerPosition(float centered, boolean restsAtFloor) {
        return restsAtFloor ? (centered + 1) / 2 : Math.max(0, centered);
    }

    static final class Raw {
        final BitSet keys = new BitSet();
        final float[] axes = new float[AXES];

        void reset(Range[] ranges) {
            keys.clear();
            for (int axis = 0; axis < axes.length; axis++) {
                axes[axis] = ranges[axis] == null ? 0 : ranges[axis].rest();
            }
        }
    }

    /** A key or one direction of an axis. Origin records the normalized resting position. */
    record Binding(int code, int direction, float origin) {
        static Binding key(int code) { return new Binding(code, 0, 0); }
        static Binding axis(int code, int direction, float origin) { return new Binding(code, direction, origin); }

        float read(Raw raw, boolean analog) {
            if (direction == 0) return raw.keys.get(code) ? 1 : 0;
            float delta = (raw.axes[code] - origin) * direction;
            float extent = delta >= 0 ? 1 - origin * direction : 1 + origin * direction;
            if (extent <= 0 || (!analog && delta <= 0)) return 0;
            return Math.max(-1, Math.min(1, delta / extent));
        }

        boolean overlaps(Binding other, boolean analog, boolean otherAnalog) {
            if (code != other.code || (direction == 0) != (other.direction == 0)) return false;
            return direction == other.direction || analog || otherAnalog;
        }

        String encode() { return code + "," + direction + "," + origin; }

        static Binding decode(String text) {
            if (text == null) return null;
            String[] parts = text.split(",", -1);
            if (parts.length != 3) return null;
            try {
                int code = Integer.parseInt(parts[0]);
                int direction = Integer.parseInt(parts[1]);
                float origin = Float.parseFloat(parts[2]);
                if (code < 0 || direction < -1 || direction > 1 || !Float.isFinite(origin)
                        || Math.abs(origin) > 1 || code >= (direction == 0 ? 4096 : AXES)) return null;
                return new Binding(code, direction, origin);
            } catch (NumberFormatException malformed) {
                return null;
            }
        }
    }

    static void shapeStick(float[] values, int xIndex, int yIndex, float deadzone) {
        float x = values[xIndex];
        float y = values[yIndex];
        float magnitude = (float) Math.hypot(x, y);
        float scale = magnitude <= deadzone ? 0 : Math.min(1, (magnitude - deadzone) / (1 - deadzone)) / magnitude;
        values[xIndex] = x * scale;
        values[yIndex] = y * scale;
    }

    static float deadzone(float value) {
        return Float.isFinite(value) ? Math.max(0, Math.min(MAX_DEADZONE, value)) : DEFAULT_DEADZONE;
    }

    static final class Capture {
        final Binding[] bindings;
        private final int firstStick;
        private final float[] resting = new float[AXES];
        private boolean waiting = true;
        private int step;

        Capture(int controls, int firstStick, Range[] ranges) {
            bindings = new Binding[controls];
            this.firstStick = firstStick;
            for (int i = 0; i < AXES; i++) {
                if (ranges[i] != null) resting[i] = ranges[i].rest();
            }
        }

        int step() { return step; }
        boolean waiting() { return waiting && step < bindings.length; }

        boolean update(Raw raw, Range[] ranges) {
            if (step == bindings.length) return false;
            if (waiting) {
                if (!raw.keys.isEmpty()) return false;
                for (int axis = 0; axis < AXES; axis++) {
                    if (ranges[axis] != null && Math.abs(raw.axes[axis] - resting[axis]) > RELEASE_THRESHOLD) return false;
                }
                System.arraycopy(raw.axes, 0, resting, 0, AXES);
                waiting = false;
                return true;
            }
            boolean analog = step >= firstStick;
            Binding choice = null;
            if (!analog) {
                for (int key = raw.keys.nextSetBit(0); key >= 0; key = raw.keys.nextSetBit(key + 1)) {
                    Binding candidate = Binding.key(key);
                    if (available(candidate, false)) {
                        choice = candidate;
                        break;
                    }
                }
            }
            if (choice == null) {
                float strongest = CAPTURE_THRESHOLD;
                for (int axis = 0; axis < AXES; axis++) {
                    Range range = ranges[axis];
                    if (range == null || (analog && (!range.bipolar() || range.trigger()))) continue;
                    float delta = raw.axes[axis] - resting[axis];
                    if (Math.abs(delta) < CAPTURE_THRESHOLD) continue;
                    Binding candidate = Binding.axis(axis, delta < 0 ? -1 : 1, resting[axis]);
                    float magnitude = candidate.read(raw, false);
                    if (magnitude >= strongest && available(candidate, analog)) {
                        if (choice != null && strongest == magnitude) continue;
                        strongest = magnitude;
                        choice = candidate;
                    }
                }
            }
            if (choice == null) return false;
            bindings[step] = choice;
            skip();
            return true;
        }

        void skip() {
            if (step < bindings.length) step++;
            rearm();
        }

        void back() {
            if (step == 0) return;
            step--;
            Arrays.fill(bindings, step, bindings.length, null);
            rearm();
        }

        void rearm() { waiting = true; }

        private boolean available(Binding candidate, boolean analog) {
            for (int previous = 0; previous < step; previous++) {
                Binding binding = bindings[previous];
                if (binding != null && candidate.overlaps(binding, analog, previous >= firstStick)) return false;
            }
            return true;
        }
    }
}
