package com.genisson.sotc;

import static android.view.KeyEvent.*;
import static android.view.MotionEvent.*;

import android.content.Context;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;
import java.util.TreeMap;
import java.util.function.IntConsumer;

import com.genisson.sotc.ControllerMapping.Binding;
import com.genisson.sotc.ControllerMapping.Capture;
import com.genisson.sotc.ControllerMapping.Range;
import com.genisson.sotc.ControllerMapping.Raw;

/** Runs on the UI thread in either the launcher or game process. */
final class AndroidController implements AutoCloseable, InputManager.InputDeviceListener {
    enum Control {
        CROSS(1 << 14), CIRCLE(1 << 13), SQUARE(1 << 15), TRIANGLE(1 << 12),
        SELECT(1), START(1 << 3), L1(1 << 10), R1(1 << 11), L2(1 << 8), R2(1 << 9),
        L3(1 << 1), R3(1 << 2), UP(1 << 4), DOWN(1 << 6), LEFT(1 << 7), RIGHT(1 << 5),
        LEFT_X(0), LEFT_Y(0), RIGHT_X(0), RIGHT_Y(0);

        final int mask;
        Control(int mask) { this.mask = mask; }
    }

    static final class Device {
        final int id;
        final String name;
        final int vendorId;
        final int productId;
        final int promptStyle;
        final boolean automatic;
        private final String descriptor;

        Device(InputDevice device) {
            id = device.getId();
            name = device.getName();
            vendorId = device.getVendorId();
            productId = device.getProductId();
            promptStyle = ControllerMapping.promptStyle(vendorId, name);
            boolean[] confirm = device.hasKeys(KEYCODE_BUTTON_A, KEYCODE_DPAD_CENTER);
            automatic = confirm[0] || confirm[1];
            descriptor = device.getDescriptor();
        }
    }

    static final class Snapshot {
        final int buttons;
        final float lx, ly, rx, ry, leftTrigger, rightTrigger;

        Snapshot(int buttons, float lx, float ly, float rx, float ry, float leftTrigger, float rightTrigger) {
            this.buttons = buttons;
            this.lx = lx;
            this.ly = ly;
            this.rx = rx;
            this.ry = ry;
            this.leftTrigger = leftTrigger;
            this.rightTrigger = rightTrigger;
        }

        boolean active() {
            return buttons != 0 || Math.hypot(lx, ly) > .25 || Math.hypot(rx, ry) > .25;
        }

        boolean promptActivitySince(Snapshot previous) {
            return (buttons & ~previous.buttons) != 0
                    || ControllerMapping.promptStickActivity(previous.lx, previous.ly, lx, ly)
                    || ControllerMapping.promptStickActivity(previous.rx, previous.ry, rx, ry);
        }
    }

    private static final Control[] CONTROLS = Control.values();
    private static final int FIRST_STICK = Control.LEFT_X.ordinal();
    private static final int NO_DEVICE = -1;
    static final Snapshot NEUTRAL = new Snapshot(0, 0, 0, 0, 0, 0, 0);

    private final Context context;
    private final Uri preferences;
    private final InputManager manager;
    private final Runnable changed;
    private final IntConsumer promptActivity;
    private final TreeMap<Integer, State> states = new TreeMap<>();
    private int activeDevice = NO_DEVICE;
    private int mappingDevice = NO_DEVICE;
    private Capture capture;
    private boolean closed;
    private long clearedAt;

    AndroidController(Context context, Runnable changed) {
        this(context, changed, null);
    }

    AndroidController(Context context, Runnable changed, IntConsumer promptActivity) {
        this.context = context.getApplicationContext();
        this.changed = changed;
        this.promptActivity = promptActivity;
        preferences = Uri.parse("content://" + context.getPackageName() + ".game-options");
        manager = context.getSystemService(InputManager.class);
        if (manager != null) {
            manager.registerInputDeviceListener(this, new Handler(Looper.getMainLooper()));
            for (int id : manager.getInputDeviceIds()) add(manager.getInputDevice(id));
        }
    }

    List<Device> devices() {
        List<Device> devices = new ArrayList<>(states.size());
        for (State state : states.values()) devices.add(state.device);
        return devices;
    }

    Snapshot snapshot(int deviceId) {
        State state = states.get(deviceId);
        return state == null ? NEUTRAL : state.snapshot;
    }

    Snapshot activeSnapshot() {
        if (states.containsKey(activeDevice)) return snapshot(activeDevice);
        return states.isEmpty() ? NEUTRAL : states.firstEntry().getValue().snapshot;
    }

    int activeDeviceId() { return activeDevice; }

    boolean hasDevice(int deviceId) { return states.containsKey(deviceId); }
    boolean hasConnectedController() { return !states.isEmpty(); }

    boolean isCustom(int deviceId) {
        State state = states.get(deviceId);
        return state != null && state.custom != null;
    }

    float deadzone(int deviceId) {
        State state = states.get(deviceId);
        return state == null ? ControllerMapping.DEFAULT_DEADZONE : state.deadzone;
    }

    boolean setDeadzone(int deviceId, float value) {
        State state = states.get(deviceId);
        if (state == null) return false;
        Bundle update = new Bundle();
        update.putFloat("deadzone", ControllerMapping.deadzone(value));
        return updateProfile(state, update);
    }

    boolean resetMapping(int deviceId) {
        State state = states.get(deviceId);
        if (state == null) return false;
        Bundle update = new Bundle();
        update.putStringArray("bindings", null);
        return updateProfile(state, update);
    }

    void startMapping(int deviceId) {
        State state = states.get(deviceId);
        if (state == null) return;
        mappingDevice = deviceId;
        capture = new Capture(CONTROLS.length, FIRST_STICK, state.ranges);
        capture.update(state.raw, state.ranges);
        changed.run();
    }

    boolean isMapping() { return capture != null; }

    Control mappingControl() {
        return capture == null || capture.step() == CONTROLS.length ? null : CONTROLS[capture.step()];
    }

    boolean waitingForRelease() { return capture != null && capture.waiting(); }

    void skipMappingControl() {
        if (capture == null) return;
        capture.skip();
        armCapture();
        changed.run();
    }

    void previousMappingControl() {
        if (capture == null) return;
        capture.back();
        armCapture();
        changed.run();
    }

    private void armCapture() {
        State state = states.get(mappingDevice);
        if (state != null && capture != null && capture.waiting()) capture.update(state.raw, state.ranges);
    }

    void cancelMapping() {
        if (capture == null) return;
        clearMapping();
        changed.run();
    }

    boolean saveMapping() {
        State state = states.get(mappingDevice);
        if (capture == null || state == null || mappingControl() != null
                || capture.bindings[Control.CROSS.ordinal()] == null) return false;
        String[] encoded = new String[CONTROLS.length];
        for (int i = 0; i < encoded.length; i++) {
            if (capture.bindings[i] != null) encoded[i] = capture.bindings[i].encode();
        }
        Bundle update = new Bundle();
        update.putStringArray("bindings", encoded);
        if (!writeProfile(state, update)) return false;
        clearMapping();
        changed.run();
        return true;
    }

    private void clearMapping() {
        capture = null;
        mappingDevice = NO_DEVICE;
    }

    boolean onKey(KeyEvent event) {
        int code = event.getKeyCode();
        int action = event.getAction();
        if (code == KEYCODE_UNKNOWN || code == KEYCODE_HOME || code == KEYCODE_POWER || code == KEYCODE_BUTTON_MODE
                || code == KEYCODE_VOLUME_UP || code == KEYCODE_VOLUME_DOWN || code == KEYCODE_VOLUME_MUTE
                || (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP)) return false;
        State state = stateFor(event.getDevice());
        if (state == null || (!controllerSource(event.getSource()) && !event.isFromSource(InputDevice.SOURCE_DPAD)
                && !KeyEvent.isGamepadButton(code))) return false;
        boolean down = action == KeyEvent.ACTION_DOWN && !event.isCanceled();
        if (state.raw.keys.get(code) != down
                && (!down || (event.getRepeatCount() == 0 && event.getDownTime() >= clearedAt))) {
            state.raw.keys.set(code, down);
            inputChanged(state);
        }
        // Suppress controller navigation from the setup dialog while testing or capturing.
        return state.usesKey(code) || isMapping() || KeyEvent.isGamepadButton(code)
                || (code >= KEYCODE_DPAD_UP && code <= KEYCODE_DPAD_CENTER);
    }

    boolean onMotion(MotionEvent event) {
        if (!controllerSource(event.getSource()) || event.getActionMasked() != MotionEvent.ACTION_MOVE) return false;
        State state = stateFor(event.getDevice());
        if (state == null) return false;
        for (int history = 0; history <= event.getHistorySize(); history++) {
            for (int axis : state.presentAxes) {
                float sample = history == event.getHistorySize()
                        ? event.getAxisValue(axis) : event.getHistoricalAxisValue(axis, history);
                state.readAxis(axis, sample);
            }
            inputChanged(state);
        }
        return true;
    }

    void clearInput() {
        clearedAt = SystemClock.uptimeMillis();
        for (State state : states.values()) state.clear();
        activeDevice = NO_DEVICE;
        if (capture != null) capture.rearm();
        changed.run();
    }

    void reloadProfiles() {
        for (State state : states.values()) {
            loadProfile(state);
            state.sample();
        }
        changed.run();
    }

    @Override public void onInputDeviceAdded(int id) {
        if (closed) return;
        if (add(manager.getInputDevice(id)) != null) changed.run();
    }

    @Override public void onInputDeviceRemoved(int id) {
        if (closed) return;
        if (remove(id) != null) changed.run();
    }

    @Override public void onInputDeviceChanged(int id) {
        if (closed) return;
        State removed = remove(id);
        State added = add(manager.getInputDevice(id));
        if (removed != null || added != null) changed.run();
    }

    @Override public void close() {
        if (closed) return;
        closed = true;
        if (manager != null) manager.unregisterInputDeviceListener(this);
        states.clear();
        clearMapping();
    }

    static boolean isController(InputDevice device) {
        return device != null && !device.isVirtual() && !isXiaomiSyntheticGamepad(device)
                && (controllerSource(device.getSources())
                || (device.supportsSource(InputDevice.SOURCE_DPAD)
                    && device.getKeyboardType() != InputDevice.KEYBOARD_TYPE_ALPHABETIC));
    }

    private static boolean isXiaomiSyntheticGamepad(InputDevice device) {
        // This OEM input reports GAMEPAD and does not set Android's virtual flag.
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q
                && device.getSources() == (InputDevice.SOURCE_KEYBOARD | InputDevice.SOURCE_GAMEPAD)
                && ControllerMapping.isXiaomiSyntheticGamepad(
                        device.getName(), device.getVendorId(), device.getProductId(), device.isExternal())
                && device.getMotionRanges().isEmpty();
    }

    private static boolean controllerSource(int source) {
        return (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private State stateFor(InputDevice device) {
        if (closed || !isController(device)) return null;
        State state = states.get(device.getId());
        if (state != null && !Objects.equals(state.device.descriptor, device.getDescriptor())) {
            remove(device.getId());
            state = null;
        }
        if (state == null) {
            state = add(device);
            changed.run();
        }
        return state;
    }

    private State add(InputDevice device) {
        if (!isController(device)) return null;
        State state = states.get(device.getId());
        if (state != null) return state;
        state = new State(device);
        loadProfile(state);
        states.put(device.getId(), state);
        return state;
    }

    private State remove(int id) {
        State removed = states.remove(id);
        if (mappingDevice == id) clearMapping();
        if (activeDevice == id) {
            activeDevice = NO_DEVICE;
            for (State state : states.values()) {
                if (state.snapshot.active()) {
                    activeDevice = state.device.id;
                    break;
                }
            }
        }
        return removed;
    }

    private void inputChanged(State state) {
        boolean mappingUpdating = capture != null && mappingDevice == state.device.id
                && capture.update(state.raw, state.ranges);
        Snapshot previous = state.snapshot;
        boolean sampleChanged = state.sample();
        if (sampleChanged && state.snapshot.active()) activeDevice = state.device.id;
        if (sampleChanged && promptActivity != null && state.snapshot.promptActivitySince(previous)) {
            promptActivity.accept(state.device.promptStyle);
        }
        if (mappingUpdating || sampleChanged) changed.run();
    }

    private boolean updateProfile(State state, Bundle update) {
        if (!writeProfile(state, update)) return false;
        changed.run();
        return true;
    }

    private boolean writeProfile(State state, Bundle update) {
        Bundle result = profileCall("controller-write", state, update);
        if (result == null || !result.getBoolean("saved")) return false;
        setProfile(state, result);
        state.sample();
        return true;
    }

    private void loadProfile(State state) {
        Bundle profile = profileCall("controller-read", state, null);
        if (profile != null) setProfile(state, profile);
    }

    private Bundle profileCall(String method, State state, Bundle arguments) {
        try {
            String key = state.device.descriptor;
            if (key == null || key.isEmpty()) return null;
            return context.getContentResolver().call(preferences, method, key, arguments);
        } catch (RuntimeException storageFailure) {
            Log.w("SOTC", "Could not access controller settings", storageFailure);
            return null;
        }
    }

    private static void setProfile(State state, Bundle profile) {
        state.deadzone = ControllerMapping.deadzone(profile.getFloat("deadzone", ControllerMapping.DEFAULT_DEADZONE));
        String[] encoded = profile.getStringArray("bindings");
        state.custom = null;
        if (encoded != null && encoded.length == CONTROLS.length) {
            Binding[] bindings = new Binding[CONTROLS.length];
            for (int i = 0; i < bindings.length; i++) bindings[i] = Binding.decode(encoded[i]);
            if (bindings[Control.CROSS.ordinal()] != null) state.custom = bindings;
        }
    }

    private static final class State {
        final Device device;
        final Range[] ranges = new Range[ControllerMapping.AXES];
        final Raw raw = new Raw();
        final Binding[][] automatic = new Binding[CONTROLS.length][];
        final int[] presentAxes;
        final float[] values = new float[CONTROLS.length];
        final boolean[] blockedAxes = new boolean[ControllerMapping.AXES];
        final boolean[] signedTriggers = new boolean[ControllerMapping.AXES];
        Snapshot snapshot = NEUTRAL;
        Binding[] custom;
        float deadzone = ControllerMapping.DEFAULT_DEADZONE;

        State(InputDevice input) {
            device = new Device(input);
            for (InputDevice.MotionRange range : input.getMotionRanges()) {
                int axis = range.getAxis();
                if (axis < 0 || axis >= ranges.length || !controllerSource(range.getSource())
                        || !Float.isFinite(range.getMin()) || !Float.isFinite(range.getMax())
                        || range.getMax() <= range.getMin()) continue;
                boolean trigger = axis == AXIS_LTRIGGER || axis == AXIS_RTRIGGER
                        || axis == AXIS_BRAKE || axis == AXIS_GAS;
                boolean midpoint = (axis == AXIS_X || axis == AXIS_Y) && range.getMin() >= 0;
                float flat = Float.isFinite(range.getFlat()) ? Math.max(0, range.getFlat()) : 0;
                ranges[axis] = new Range(range.getMin(), range.getMax(), flat, trigger, midpoint);
            }
            int count = 0;
            for (Range range : ranges) if (range != null) count++;
            presentAxes = new int[count];
            int position = 0;
            for (int axis = 0; axis < ranges.length; axis++) if (ranges[axis] != null) presentAxes[position++] = axis;
            configureDefaults();
            raw.reset(ranges);
        }

        private void defaults(Control control, Binding... sources) {
            automatic[control.ordinal()] = sources;
        }

        private Binding axis(int code, int direction) {
            Range range = ranges[code];
            return range == null ? null : Binding.axis(code, direction, range.rest());
        }

        private Binding stick(int code) {
            Range range = ranges[code];
            return range != null && range.bipolar() ? axis(code, 1) : null;
        }

        private void configureDefaults() {
            defaults(Control.CROSS, Binding.key(KEYCODE_BUTTON_A), Binding.key(KEYCODE_DPAD_CENTER));
            defaults(Control.CIRCLE, Binding.key(KEYCODE_BUTTON_B));
            defaults(Control.SQUARE, Binding.key(KEYCODE_BUTTON_X));
            defaults(Control.TRIANGLE, Binding.key(KEYCODE_BUTTON_Y));
            defaults(Control.SELECT, Binding.key(KEYCODE_BUTTON_SELECT));
            defaults(Control.START, Binding.key(KEYCODE_BUTTON_START));
            defaults(Control.L1, Binding.key(KEYCODE_BUTTON_L1));
            defaults(Control.R1, Binding.key(KEYCODE_BUTTON_R1));
            defaults(Control.L2, Binding.key(KEYCODE_BUTTON_L2), axis(AXIS_LTRIGGER, 1), axis(AXIS_BRAKE, 1));
            defaults(Control.R2, Binding.key(KEYCODE_BUTTON_R2), axis(AXIS_RTRIGGER, 1), axis(AXIS_GAS, 1));
            defaults(Control.L3, Binding.key(KEYCODE_BUTTON_THUMBL));
            defaults(Control.R3, Binding.key(KEYCODE_BUTTON_THUMBR));
            defaults(Control.UP, Binding.key(KEYCODE_DPAD_UP), axis(AXIS_HAT_Y, -1));
            defaults(Control.DOWN, Binding.key(KEYCODE_DPAD_DOWN), axis(AXIS_HAT_Y, 1));
            defaults(Control.LEFT, Binding.key(KEYCODE_DPAD_LEFT), axis(AXIS_HAT_X, -1));
            defaults(Control.RIGHT, Binding.key(KEYCODE_DPAD_RIGHT), axis(AXIS_HAT_X, 1));
            defaults(Control.LEFT_X, stick(AXIS_X));
            defaults(Control.LEFT_Y, stick(AXIS_Y));
            Binding zx = stick(AXIS_Z);
            Binding zy = stick(AXIS_RZ);
            Binding rx = stick(AXIS_RX);
            Binding ry = stick(AXIS_RY);
            if ((zx == null || zy == null) && rx != null && ry != null) {
                defaults(Control.RIGHT_X, rx);
                defaults(Control.RIGHT_Y, ry);
            } else {
                defaults(Control.RIGHT_X, zx != null ? zx : rx);
                defaults(Control.RIGHT_Y, zy != null ? zy : ry);
            }
        }

        private float value(int index) {
            if (custom != null) {
                Binding binding = custom[index];
                return binding == null ? 0 : binding.read(raw, index >= FIRST_STICK);
            }
            float strongest = 0;
            for (Binding binding : automatic[index]) {
                if (binding == null) continue;
                float value = binding.read(raw, index >= FIRST_STICK);
                if (Math.abs(value) > Math.abs(strongest)) strongest = value;
            }
            return strongest;
        }

        boolean usesKey(int code) {
            if (custom != null) {
                for (Binding binding : custom) {
                    if (binding != null && binding.direction() == 0 && binding.code() == code) return true;
                }
                return false;
            }
            return code == KEYCODE_DPAD_CENTER;
        }

        void clear() {
            for (int axis : presentAxes) {
                Range range = ranges[axis];
                blockedAxes[axis] |= Math.abs(raw.axes[axis] - range.rest()) > .28f;
            }
            raw.reset(ranges);
            snapshot = NEUTRAL;
        }

        void readAxis(int axis, float input) {
            Range range = ranges[axis];
            float sample = range.centered(input);
            if (range.trigger() && range.bipolar()) {
                signedTriggers[axis] |= sample < -.5f;
                sample = ControllerMapping.triggerPosition(sample, signedTriggers[axis]);
            }
            if (blockedAxes[axis] && Math.abs(sample - range.rest()) <= .28f) blockedAxes[axis] = false;
            raw.axes[axis] = blockedAxes[axis] ? range.rest() : sample;
        }

        boolean sample() {
            int buttons = 0;
            for (int i = 0; i < CONTROLS.length; i++) values[i] = value(i);
            for (int i = 0; i < FIRST_STICK; i++) {
                int mask = CONTROLS[i].mask;
                boolean trigger = CONTROLS[i] == Control.L2 || CONTROLS[i] == Control.R2;
                boolean wasDown = (snapshot.buttons & mask) != 0;
                float threshold = trigger ? (wasDown ? .2f : .35f) : (wasDown ? .35f : .55f);
                if (values[i] > threshold) buttons |= mask;
            }
            ControllerMapping.shapeStick(values, FIRST_STICK, FIRST_STICK + 1, deadzone);
            ControllerMapping.shapeStick(values, FIRST_STICK + 2, FIRST_STICK + 3, deadzone);
            float lx = values[FIRST_STICK], ly = values[FIRST_STICK + 1];
            float rx = values[FIRST_STICK + 2], ry = values[FIRST_STICK + 3];
            float lt = values[Control.L2.ordinal()], rt = values[Control.R2.ordinal()];
            if (buttons == snapshot.buttons && lx == snapshot.lx && ly == snapshot.ly && rx == snapshot.rx
                    && ry == snapshot.ry && lt == snapshot.leftTrigger && rt == snapshot.rightTrigger) return false;
            snapshot = new Snapshot(buttons, lx, ly, rx, ry, lt, rt);
            return true;
        }
    }
}
