package com.genisson.sotc;

public final class TouchInputStateTest {
    public static void main(String[] args) {
        ps2ButtonBits();
        dpadDirections();
        gripWhileMovingAndJumping();
        slideButtonsAndSharedHolds();
        cameraWithOtherFingers();
        cameraCrossesControlsWithoutPressing();
        cameraScalesWithSpeedAndResolution();
        cameraSpeedIgnoresEventCadence();
        cameraStopsOnStationarySamples();
        cameraHistoryKeepsLatestDirectionAndInversion();
        slowCameraDragCrossesGuestDeadZone();
        cameraFiltersJitterAndAccumulatesSlowMotion();
        cancelAndReusePointerIds();
        System.out.println("TouchInputStateTest passed");
    }

    private static void ps2ButtonBits() {
        equal(0x0001, TouchInputState.SELECT, "select bit");
        equal(0x0008, TouchInputState.START, "start bit");
        equal(TouchInputState.START, TouchInputState.MAP, "map uses PS2 Start");
        equal(0x0010, TouchInputState.UP, "d-pad up bit");
        equal(0x0020, TouchInputState.RIGHT, "d-pad right bit");
        equal(0x0040, TouchInputState.DOWN, "d-pad down bit");
        equal(0x0080, TouchInputState.LEFT, "d-pad left bit");
        equal(0x0400, TouchInputState.L1, "L1 bit");
        equal(0x0800, TouchInputState.R1, "R1 bit");
        equal(0x1000, TouchInputState.TRIANGLE, "triangle bit");
        equal(0x2000, TouchInputState.CIRCLE, "circle bit");
        equal(0x4000, TouchInputState.CROSS, "cross bit");
        equal(0x8000, TouchInputState.SQUARE, "square bit");
    }

    private static void dpadDirections() {
        equal(0, TouchInputState.dpadDirection(.1f, -.2f), "D-pad center is neutral");
        equal(TouchInputState.UP, TouchInputState.dpadDirection(0, -.6f), "D-pad up");
        equal(TouchInputState.RIGHT, TouchInputState.dpadDirection(.6f, 0), "D-pad right");
        equal(TouchInputState.DOWN, TouchInputState.dpadDirection(0, .6f), "D-pad down");
        equal(TouchInputState.LEFT, TouchInputState.dpadDirection(-.6f, 0), "D-pad left");
        equal(TouchInputState.LEFT, TouchInputState.dpadDirection(-.7f, .6f), "diagonal chooses dominant axis");
        equal(TouchInputState.UP, TouchInputState.dpadDirection(-.6f, -.6f), "diagonal chooses one direction");
    }

    private static void gripWhileMovingAndJumping() {
        TouchInputState input = makeInput();
        input.pointerDown(22, 0, 0, 100, TouchInputState.R1, false, false);
        input.pointerDown(3, 55, 45, 101, 0, true, false);
        near(0, input.moveX, "joystick radial dead zone x");
        near(0, input.moveY, "joystick radial dead zone y");
        input.pointerMove(3, 150, 150, 115, 0);
        near(.7071068f, input.moveX, "right diagonal clamped radially");
        near(.7071068f, input.moveY, "down diagonal clamped radially");
        input.pointerDown(31, 0, 0, 120, TouchInputState.TRIANGLE, false, false);
        equal(TouchInputState.R1 | TouchInputState.TRIANGLE, input.buttons, "grip and jump");
        input.pointerUp(31);
        equal(TouchInputState.R1, input.buttons, "jump release preserves grip");
        input.pointerUp(3);
        near(0, input.moveX, "joystick release x");
        near(0, input.moveY, "joystick release y");
        equal(TouchInputState.R1, input.buttons, "joystick release preserves grip");
        input.pointerUp(22);
        equal(0, input.buttons, "grip release");
    }

    private static void slideButtonsAndSharedHolds() {
        TouchInputState input = makeInput();
        input.pointerDown(12, 0, 0, 100, TouchInputState.SQUARE, false, false);
        input.pointerDown(23, 0, 0, 102, TouchInputState.SQUARE, false, false);
        input.pointerMove(12, 110, 20, 117, 0);
        equal(TouchInputState.SQUARE, input.buttons, "second hold remains on slide out");
        near(0, input.cameraX, "button slide cannot capture camera");
        input.pointerUp(23);
        equal(0, input.buttons, "all holders left the button");
        input.pointerMove(12, 200, 20, 130, TouchInputState.CIRCLE);
        equal(TouchInputState.CIRCLE, input.buttons, "slide into action");
        input.pointerMove(12, 230, 20, 145, TouchInputState.CROSS);
        equal(TouchInputState.CROSS, input.buttons, "slide from action to Agro");
        input.pointerUp(12);
        equal(0, input.buttons, "button pointer release");
    }

    private static void cameraWithOtherFingers() {
        TouchInputState input = makeInput();
        input.pointerDown(3, 50, 50, 100, 0, true, false);
        input.pointerDown(9, 400, 50, 100, 0, false, true);
        input.pointerDown(18, 470, 60, 101, 0, false, true);
        input.pointerMove(18, 500, 105, 105, TouchInputState.R1);
        input.pointerMove(3, 15, 50, 116, 0);
        input.pointerMove(9, 408, 54, 116, 0);
        near(-.89442719f, input.cameraX, "rightward camera drag");
        near(-.44721359f, input.cameraY, "downward camera drag");
        equal(TouchInputState.R1, input.buttons, "second free finger may slide into grip");
        input.expireCamera(157);
        near(-.89442719f, input.cameraX, "latest camera sample remains briefly available");
        input.expireCamera(158);
        near(0, input.cameraX, "stationary camera zeros x");
        near(0, input.cameraY, "stationary camera zeros y");
        equal(TouchInputState.R1, input.buttons, "camera timeout preserves grip");
        if (input.moveX >= 0) {
            throw new AssertionError("camera timeout cleared left joystick");
        }
        input.pointerMove(9, 420, 54, 171, 0);
        input.pointerUp(9);
        near(0, input.cameraX, "camera release zeros latest movement immediately");
        equal(TouchInputState.R1, input.buttons, "camera release preserves grip");
    }

    private static void cameraCrossesControlsWithoutPressing() {
        TouchInputState input = makeInput();
        input.pointerDown(13, 580, 70, 100, TouchInputState.TRIANGLE, false, false);
        input.pointerMove(13, 500, 70, 116, 0);
        near(0, input.cameraX, "gesture begun on triangle remains a button gesture");
        equal(0, input.buttons, "sliding off the triangle releases it");
        input.pointerDown(14, 500, 70, 120, 0, false, true);
        input.pointerMove(14, 600, 70, 133, TouchInputState.CIRCLE);
        near(-1, input.cameraX, "right drag continues over a button");
        equal(0, input.buttons, "camera finger cannot press a button");
        input.pointerMove(14, 450, 70, 146, 0);
        near(1, input.cameraX, "camera reverses immediately when the finger reverses");
    }

    private static void cameraScalesWithSpeedAndResolution() {
        TouchInputState input = makeInput();
        input.pointerDown(17, 500, 200, 100, 0, false, true);
        input.pointerMove(17, 503, 198, 116, 0);
        float lowResolutionCameraX = input.cameraX;
        float lowResolutionCameraY = input.cameraY;

        input.reset();
        input.configureGeometry(100, 100, 200, 2000);
        input.pointerDown(17, 1000, 400, 100, 0, false, true);
        input.pointerMove(17, 1012, 392, 132, 0);
        near(lowResolutionCameraX, input.cameraX, "camera x uses relative screen speed");
        near(lowResolutionCameraY, input.cameraY, "camera y uses relative screen speed");

        input.configureCamera(2, true, true);
        input.pointerMove(17, 1018, 388, 148, 0);
        near(.8320503f, input.cameraX, "inverted x with doubled sensitivity");
        near(-.5547002f, input.cameraY, "inverted y with doubled sensitivity");
        input.pointerMove(17, 1090, 512, 156, 0);
        near(1, (float) Math.hypot(input.cameraX, input.cameraY), "camera magnitude saturates");
        near(72f / 124f, input.cameraX / input.cameraY, "camera retains direction at maximum speed");
    }

    private static void cameraSpeedIgnoresEventCadence() {
        float expectedX = 0;
        float expectedY = 0;
        for (int interval : new int[]{64, 32, 16, 8, 4, 2}) {
            TouchInputState input = makeInput();
            input.pointerDown(17, 400, 200, 100, 0, false, true);
            for (int elapsed = interval; elapsed <= 64; elapsed += interval) {
                input.pointerMove(17, 400 + elapsed * .125f, 200 + elapsed * .0625f,
                        100 + elapsed, 0);
            }
            if (interval == 64) {
                expectedX = input.cameraX;
                expectedY = input.cameraY;
                check(Math.hypot(expectedX, expectedY) > .4f, "constant drag turns the camera");
            } else {
                near(expectedX, input.cameraX, "camera x agrees across event intervals");
                near(expectedY, input.cameraY, "camera y agrees across event intervals");
            }
        }

        TouchInputState input = makeInput();
        input.pointerDown(17, 400, 200, 100, 0, false, true);
        input.pointerMove(17, 404, 200, 600, 0);
        check(input.cameraX < -.42f && input.cameraX > -.46f,
                "movement after a long hold uses actual elapsed time");
    }

    private static void cameraStopsOnStationarySamples() {
        TouchInputState input = makeInput();
        input.pointerDown(19, 0, 0, 100, TouchInputState.R1, false, false);
        input.pointerDown(3, 50, 50, 100, 0, true, false);
        input.pointerDown(9, 400, 100, 100, 0, false, true);
        input.pointerMove(3, 95, 75, 110, 0);
        input.pointerMove(9, 408, 100, 116, 0);
        input.pointerMove(9, 408.04f, 100, 132, 0);
        check(input.cameraX < -.42f, "one stationary sample does not cancel a recent gesture");
        input.pointerMove(9, 408, 100, 139, 0);
        near(0, input.cameraX, "confirmed stillness cancels the axis before the timeout");
        near(0, input.cameraY, "no vertical drift when stationary");
        equal(TouchInputState.R1, input.buttons, "the camera cannot release grip");
        check(input.moveX > 0 && input.moveY > 0, "the camera cannot clear the movement stick");
        input.pointerMove(9, 408.7f, 100, 148, 0);
        check(input.cameraX < -.42f, "a small deliberate drag resumes turning");
    }

    private static void cameraHistoryKeepsLatestDirectionAndInversion() {
        TouchInputState input = makeInput();
        input.pointerDown(9, 400, 200, 100, 0, false, true);
        equal(9, input.cameraPointerId(), "history is selected by pointer ID");
        input.cameraHistory(408, 204, 116);
        input.pointerMove(9, 400, 200, 132, 0);
        check(input.cameraX > .42f && input.cameraY > 0,
                "a batched out-and-back gesture keeps its latest direction");
        float normalX = input.cameraX;
        float normalY = input.cameraY;
        input.cameraHistory(392, 196, 115);
        near(normalX, input.cameraX, "stale history cannot change the current direction");
        input.reset();
        input.configureCamera(1, true, false);
        input.pointerDown(9, 400, 200, 100, 0, false, true);
        input.cameraHistory(408, 204, 116);
        input.pointerMove(9, 400, 200, 132, 0);
        near(-normalX, input.cameraX, "inversion exactly mirrors the selected axis");
        near(normalY, input.cameraY, "one-axis inversion preserves the perpendicular axis");
        input.pointerUp(9);
        input.cameraHistory(392, 196, 148);
        near(0, input.cameraX, "released camera ignores stale history");
    }

    private static void slowCameraDragCrossesGuestDeadZone() {
        TouchInputState input = makeInput();
        input.configureGeometry(50, 50, 100, 1220);
        input.pointerDown(17, 500, 200, 100, 0, false, true);
        near(0, input.cameraX, "camera is neutral on contact");
        input.pointerMove(17, 504, 200, 132, 0);
        float originalSpeed = Math.abs(input.cameraX);
        check(originalSpeed > .65f && originalSpeed < .80f, "a slow swipe must turn smoothly");
        near(0, input.cameraY, "horizontal swipe stays horizontal");
        input.configureCamera(2.5f, false, false);
        input.pointerMove(17, 508, 200, 164, 0);
        check(Math.abs(input.cameraX) > .9f, "maximum sensitivity must respond to a slow swipe");
        input.pointerUp(17);
        near(0, input.cameraX, "camera returns to neutral on release");
    }

    private static void cameraFiltersJitterAndAccumulatesSlowMotion() {
        TouchInputState input = makeInput();
        input.pointerDown(5, 500, 100, 100, 0, false, true);
        input.pointerMove(5, 500.23f, 100.1f, 104, 0);
        input.pointerMove(5, 499.73f, 100.1f, 108, 0);
        near(0, input.cameraX, "back-and-forth sensor jitter is ignored");
        input.pointerMove(5, 500.22f, 100, 112, 0);
        input.pointerMove(5, 500.45f, 100, 120, 0);
        near(0, input.cameraX, "sub-pixel movement accumulates before producing a turn");
        input.pointerMove(5, 500.68f, 100, 128, 0);
        int rawStickX = Math.round(128 + input.cameraX * 128);
        check(Math.abs(rawStickX * (2f / 255) - 1) > .4f,
                "small accumulated drag must pass the game's 8-bit dead zone");
        input.pointerMove(5, 500.75f, 100, 163, 0);
        input.expireCamera(170);
        near(0, input.cameraX, "sensor jitter must not keep the camera active");
    }

    private static void cancelAndReusePointerIds() {
        TouchInputState input = makeInput();
        input.pointerDown(5, 0, 0, 100, TouchInputState.R1, false, false);
        input.pointerDown(1, 85, 80, 110, 0, true, false);
        input.pointerDown(8, 600, 80, 120, 0, false, true);
        input.pointerMove(8, 620, 100, 135, 0);
        input.reset();
        input.pointerMove(5, 0, 0, 140, TouchInputState.R1);
        input.pointerMove(1, 85, 80, 141, 0);
        input.pointerMove(8, 620, 105, 142, 0);
        equal(0, input.buttons, "cancel clears grip and ignores stale moves");
        near(0, input.moveX, "cancel clears left x");
        near(0, input.moveY, "cancel clears left y");
        near(0, input.cameraX, "cancel clears right x");
        near(0, input.cameraY, "cancel clears right y");
        input.pointerDown(5, 50, 50, 150, 0, true, false);
        input.pointerMove(5, -80, 50, 170, TouchInputState.R1);
        near(-1, input.moveX, "pointer ID reused by joystick");
        equal(0, input.buttons, "joystick drag cannot press outside buttons");
    }

    private static TouchInputState makeInput() {
        TouchInputState input = new TouchInputState();
        input.configureGeometry(50, 50, 100, 1000);
        return input;
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static void equal(int expected, int actual, String message) {
        if (expected != actual) {
            throw new AssertionError(message + ": expected " + expected + ", got " + actual);
        }
    }

    private static void near(float expected, float actual, String message) {
        if (Math.abs(expected - actual) > .00001f || !Float.isFinite(actual)) {
            throw new AssertionError(message + ": expected " + expected + ", got " + actual);
        }
    }
}
