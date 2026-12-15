package com.genisson.sotc;

import com.genisson.sotc.ControllerMapping.Binding;
import com.genisson.sotc.ControllerMapping.Capture;
import com.genisson.sotc.ControllerMapping.Range;
import com.genisson.sotc.ControllerMapping.Raw;

public final class ControllerMappingTest {
    private static final int CROSS = 0;
    private static final int UP = 1;
    private static final int DOWN = 2;
    private static final int RIGHT_X = 3;
    private static final int RIGHT_Y = 4;
    private static final int HAT_Y = 16;
    private static final int AXIS_RX = 12;
    private static final int AXIS_RY = 13;

    public static void main(String[] args) {
        normalizesAndShapesSticks();
        distinguishesKeysAndAxisPolarity();
        capturesAfterNeutralAndRejectsDuplicates();
        preservesAxisDirectionAcrossSavedBindings();
        selectsPromptStyleFromDeliberateActivity();
        identifiesOnlyTheInternalXiaomiSyntheticGamepad();
        System.out.println("ControllerMappingTest passed");
    }

    private static void identifiesOnlyTheInternalXiaomiSyntheticGamepad() {
        check(ControllerMapping.isXiaomiSyntheticGamepad("uinput-xiaomi", 0x0666, 0x0888, false),
                "internal Xiaomi synthetic input");
        check(!ControllerMapping.isXiaomiSyntheticGamepad("uinput-xiaomi", 0x0666, 0x0888, true),
                "external input with matching identity");
        check(!ControllerMapping.isXiaomiSyntheticGamepad("Built-in controller", 0x0666, 0x0888, false),
                "built-in controller with matching IDs");
        check(!ControllerMapping.isXiaomiSyntheticGamepad("uinput-xiaomi", 0x0666, 0x0889, false),
                "different product");
        check(!ControllerMapping.isXiaomiSyntheticGamepad("uinput-xiaomi", 0x0667, 0x0888, false),
                "different vendor");
    }

    private static void selectsPromptStyleFromDeliberateActivity() {
        int playStation = ControllerMapping.PROMPT_PLAYSTATION;
        int xbox = ControllerMapping.PROMPT_XBOX;
        check(ControllerMapping.promptStyle(0x054c, "Wireless Controller") == playStation, "Sony vendor");
        check(ControllerMapping.promptStyle(0x045e, "DualSense") == xbox, "Microsoft vendor takes priority");
        check(ControllerMapping.promptStyle(0x057e, "Pro Controller") == playStation, "Nintendo symbol fallback");
        check(ControllerMapping.promptStyle(0, "DUALSENSE Edge") == playStation, "recognized model without vendor");
        check(ControllerMapping.promptStyle(0, "Joy-Con (L)") == playStation, "Nintendo model fallback");
        check(ControllerMapping.promptStyle(0, "Generic USB gamepad") == xbox, "generic fallback");
        check(!ControllerMapping.promptStickActivity(0, 0, .05f, -.06f), "drift cannot switch prompts");
        check(!ControllerMapping.promptStickActivity(0, 0, Float.NaN, 0), "invalid input cannot switch prompts");
        check(ControllerMapping.promptStickActivity(0, 0, .3f, 0), "purposeful motion switches prompts");
        check(!ControllerMapping.promptStickActivity(.5f, .3f, .51f, .29f), "held stick noise cannot switch prompts");
        check(ControllerMapping.promptStickActivity(.5f, .3f, -.5f, .3f), "deliberate change while held switches prompts");
        check(!ControllerMapping.promptStickActivity(.5f, .3f, 0, 0), "return to neutral does not switch prompts");
    }

    private static void normalizesAndShapesSticks() {
        Range stick = new Range(-2, 3, .1f, false);
        near(stick.centered(.08f), 0, "hardware flat region");
        near(stick.centered(-1), -.5f, "negative slope");
        near(stick.centered(1.5f), .5f, "positive slope");
        near(stick.centered(Float.NaN), 0, "invalid input");
        near(stick.centered(4), 1, "clamping");
        Range unsignedStick = new Range(0, 255, 2, false, true);
        near(unsignedStick.centered(128), 0, "unsigned joystick neutral");
        near(unsignedStick.centered(0), -1, "unsigned joystick negative endpoint");
        near(unsignedStick.centered(255), 1, "unsigned joystick positive endpoint");

        float[] values = {.12f, .12f, 1, 1};
        ControllerMapping.shapeStick(values, 0, 1, .18f);
        ControllerMapping.shapeStick(values, 2, 3, .18f);
        near(values[0], 0, "radial dead zone X");
        near(values[1], 0, "radial dead zone Y");
        near((float) Math.hypot(values[2], values[3]), 1, "diagonal deflection normalized");
        near(ControllerMapping.deadzone(1), .9f, "maximum configurable dead zone");
        near(ControllerMapping.deadzone(Float.NaN), .18f, "default dead zone");
    }

    private static void distinguishesKeysAndAxisPolarity() {
        Raw raw = new Raw();
        raw.keys.set(96);
        raw.axes[HAT_Y] = -1;
        check(Binding.key(96).read(raw, false) == 1, "Android button read");
        check(Binding.axis(HAT_Y, -1, 0).read(raw, false) == 1, "negative hat step");
        check(Binding.axis(HAT_Y, 1, 0).read(raw, false) == 0, "unpressed opposite hat step");
        near(ControllerMapping.triggerPosition(0, false), 0, "centered trigger stays released");
        near(ControllerMapping.triggerPosition(-1, true), 0, "signed trigger stays released at floor");
        near(ControllerMapping.triggerPosition(0, true), .5f, "signed trigger half travel");
        near(ControllerMapping.triggerPosition(1, true), 1, "signed trigger full travel");
    }

    private static void capturesAfterNeutralAndRejectsDuplicates() {
        Range[] ranges = new Range[ControllerMapping.AXES];
        ranges[HAT_Y] = ranges[AXIS_RX] = ranges[AXIS_RY] = new Range(-1, 1, .1f, false);
        Raw raw = new Raw();
        raw.reset(ranges);
        Capture capture = new Capture(5, RIGHT_X, ranges);

        raw.keys.set(96);
        check(!capture.update(raw, ranges) && capture.waiting(), "initial held key skipped");
        raw.keys.clear();
        check(capture.update(raw, ranges) && !capture.waiting(), "neutral arms the capture");
        raw.keys.set(96);
        check(capture.update(raw, ranges) && capture.step() == UP && capture.waiting(), "button assigned");
        check(capture.bindings[CROSS].equals(Binding.key(96)), "correct button captured");
        check(!capture.update(raw, ranges), "same still-held input cannot assign next control");
        raw.keys.clear();
        capture.update(raw, ranges);
        raw.keys.set(96);
        check(!capture.update(raw, ranges), "duplicate input is skipped");
        raw.keys.clear();
        raw.axes[HAT_Y] = -1;
        check(capture.update(raw, ranges) && capture.step() == DOWN, "first hat direction assigned");
        raw.axes[HAT_Y] = 0;
        capture.update(raw, ranges);
        raw.axes[HAT_Y] = 1;
        check(capture.update(raw, ranges) && capture.step() == RIGHT_X, "opposite hat direction assigned");
        raw.reset(ranges);
        capture.update(raw, ranges);
        raw.axes[AXIS_RX] = -.85f;
        raw.axes[AXIS_RY] = .70f;
        check(capture.update(raw, ranges) && capture.step() == RIGHT_Y, "largest analog direction assigned");
        near(capture.bindings[RIGHT_X].read(raw, true), .85f, "inverted axis captured correctly");
        capture.back();
        check(capture.step() == RIGHT_X && capture.bindings[RIGHT_X] == null && capture.waiting(),
                "going back clears stale bindings and rearms");
    }

    private static void preservesAxisDirectionAcrossSavedBindings() {
        Binding axis = Binding.axis(AXIS_RX, -1, 0);
        Binding button = Binding.key(96);
        check(axis.equals(Binding.decode(axis.encode())), "axis persistence");
        check(button.equals(Binding.decode(button.encode())), "button persistence");
        check(Binding.decode("65,1,0") == null, "out-of-range axis rejected");
        check(Binding.decode("12,1,NaN") == null, "nonfinite axis origin rejected");
        check(Binding.decode("12,2,0") == null, "invalid axis direction rejected");
    }

    private static void near(float actual, float expected, String message) {
        check(Math.abs(actual - expected) < .0001f, message + " expected " + expected + ", got " + actual);
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
