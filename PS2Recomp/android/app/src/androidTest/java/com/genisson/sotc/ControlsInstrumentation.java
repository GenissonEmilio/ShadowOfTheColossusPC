package com.genisson.sotc;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

public final class ControlsInstrumentation extends Instrumentation {
    private Bundle arguments;

    @Override
    public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        this.arguments = arguments == null ? Bundle.EMPTY : arguments;
        start();
    }

    @Override
    public void onStart() {
        Bundle result = new Bundle();
        int tests = 0;
        Activity activity = null;
        SharedPreferences preferences = getTargetContext().getSharedPreferences(
                "sotc-touch-controls-instrumentation", Context.MODE_PRIVATE);
        try {
            check(preferences.edit().clear().commit(), "could not initialize test preferences");
            Intent intent = AchievementInstrumentation.launcherIntent(getTargetContext());
            activity = startActivitySync(intent);
            MainActivity launched = (MainActivity) activity;
            onMain(() -> {
                launched.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                launched.setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);
            });
            onMain(() -> LauncherLanguageInstrumentation.verify(launched));
            tests++;
            onMain(() -> AchievementInstrumentation.verify(launched));
            tests++;
            GameOptionsInstrumentation.verify(getTargetContext());
            tests++;
            GameWindowInsetsInstrumentation.verify();
            tests++;
            DiscImageImportInstrumentation.verify(getTargetContext());
            tests++;
            TexturePackInstrumentation.verify(getTargetContext());
            tests++;
            if (Boolean.parseBoolean(arguments.getString("launcherSettings"))) {
                LauncherSettingsInstrumentation.verify(this, launched);
                tests++;
            }
            if (BuildConfig.ON_DEVICE_PREPARATION) {
                OnDevicePreparationInstrumentation.verify(getTargetContext());
                tests++;
            }
            Probe probe = new Probe();
            TouchControlsView view = showHud(activity, preferences, probe);
            verifyReadableLabels(view);
            tests++;
            verifyActionLayout(view, probe);
            tests++;
            verifyGameplayControlsToggle(view, preferences, probe);
            tests++;
            verifyAutomaticGameplayControls(view, preferences, probe);
            tests++;
            verifySimultaneousControlsAndIdle(view, probe);
            tests++;
            verifyBatchedCameraGesture(view, probe);
            tests++;
            verifyButtonGesture(view, probe);
            tests++;
            verifyMapAndMenu(view, probe);
            tests++;
            verifyDpad(view, probe);
            tests++;
            verifyButtonResize(view, preferences, probe);
            tests++;
            verifyLayoutPersistence(activity, view, preferences, probe);
            tests++;
            onMain(() -> verifyResponsiveHud(launched, preferences));
            tests++;
            onMain(() -> verifyResponsiveMenu(launched));
            tests++;
            if (BuildConfig.PORTABLE) {
                PlayerPackageInstrumentation.verify(getTargetContext());
                tests++;
            }
            if (Boolean.parseBoolean(arguments.getString("screenshot"))) {
                result.putString("screenshot", takeScreenshot(activity));
            }
            result.putString("stream", "\nControlsInstrumentation passed " + tests + " checks.\n");
        } catch (Throwable failure) {
            String error = Log.getStackTraceString(failure);
            result.putString("failure", error);
            result.putString("stream", "\nControlsInstrumentation failed.\n" + error + "\n");
        } finally {
            if (activity != null) {
                Activity launched = activity;
                runOnMainSync(launched::finish);
            }
            preferences.edit().clear().commit();
        }
        result.putInt("tests", tests);
        finish(result.containsKey("failure") ? Activity.RESULT_CANCELED : Activity.RESULT_OK, result);
    }

    private TouchControlsView showHud(Activity activity, SharedPreferences preferences, Probe probe)
            throws Exception {
        AtomicReference<TouchControlsView> view = new AtomicReference<>();
        CountDownLatch layout = new CountDownLatch(1);
        onMain(() -> {
            TouchControlsView controls = new TouchControlsView(LauncherLanguage.localized(activity, "pt"), preferences);
            controls.setBackgroundColor(0xff293b37);
            controls.setListener(probe);
            controls.addOnLayoutChangeListener((v, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> {
                if (bottom > top && right - left > bottom - top) {
                    layout.countDown();
                }
            });
            view.set(controls);
            activity.setContentView(controls);
        });
        check(layout.await(5, TimeUnit.SECONDS), "HUD did not lay out in landscape");
        waitForIdleSync();
        return view.get();
    }

    private void verifySimultaneousControlsAndIdle(TouchControlsView view, Probe probe) throws Exception {
        TouchSequence touch = new TouchSequence(view);
        Contact[] contacts = new Contact[3];
        onMain(() -> {
            RectF stick = view.controlBounds(0);
            Contact move = Contact.at(19, stick);
            Contact grip = Contact.at(3, view.controlBounds(TouchInputState.R1));
            Contact camera = new Contact(27, view.getWidth() * .69f, view.getHeight() * .40f);
            float travel = Math.min(view.getWidth(), view.getHeight()) * .035f;
            touch.send(MotionEvent.ACTION_DOWN, move);
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_DOWN, 1), move, grip);
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_DOWN, 2), move, grip, camera);
            contacts[0] = move.offset(stick.width() * .32f, stick.height() * .18f);
            contacts[1] = grip;
            contacts[2] = camera.offset(travel, travel);
            touch.send(MotionEvent.ACTION_MOVE, contacts);
            check(probe.buttons == TouchInputState.R1, "grip is not active alongside both sticks");
            check(probe.moveX > 0 && probe.moveY > 0, "joystick did not move down and right");
            check(probe.cameraX < 0 && probe.cameraY < 0, "free swipe did not move the camera in the expected direction");
            check(Math.hypot(probe.cameraX, probe.cameraY) > .4, "free swipe stayed inside the game's dead zone");
            contacts[2] = Contact.at(camera.id, view.controlBounds(TouchInputState.CIRCLE));
            touch.send(MotionEvent.ACTION_MOVE, contacts);
            check(Math.hypot(probe.cameraX, probe.cameraY) > .4 && probe.buttons == TouchInputState.R1,
                    "camera drag stopped or pressed Action when crossing its button");
        });
        check(probe.cameraStopped.await(3, TimeUnit.SECONDS), "stationary finger kept the camera active");
        onMain(() -> {
            check(probe.buttons == TouchInputState.R1 && probe.moveX > 0,
                    "camera timeout released grip or joystick");
            check(probe.cameraX == 0 && probe.cameraY == 0, "camera was not neutral after the idle delay");
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_UP, 1), contacts);
            check(probe.buttons == 0 && probe.moveX > 0, "lifting the middle pointer released the wrong control");
            float adjustment = view.controlBounds(0).width() * .08f;
            touch.send(MotionEvent.ACTION_MOVE, contacts[2], contacts[0].offset(-adjustment, 0));
            check(probe.moveX > 0 && probe.cameraX == 0, "pointer index change confused the joystick with the camera");
            touch.send(MotionEvent.ACTION_CANCEL, contacts[2], contacts[0]);
            check(probe.isNeutral(), "cancellation left the joystick, camera or a button active");
        });
    }

    private void verifyBatchedCameraGesture(TouchControlsView view, Probe probe) throws Exception {
        onMain(() -> {
            float x = view.getWidth() * .69f;
            float y = view.getHeight() * .40f;
            float travel = view.getHeight() * .01f;
            long now = SystemClock.uptimeMillis();
            long downTime = now - 32;
            MotionEvent down = MotionEvent.obtain(downTime, downTime, MotionEvent.ACTION_DOWN, x, y, 0);
            MotionEvent move = MotionEvent.obtain(downTime, now - 16, MotionEvent.ACTION_MOVE, x + travel, y, 0);
            MotionEvent up = MotionEvent.obtain(downTime, now, MotionEvent.ACTION_UP, x, y, 0);
            try {
                down.setSource(InputDevice.SOURCE_TOUCHSCREEN);
                move.setSource(InputDevice.SOURCE_TOUCHSCREEN);
                up.setSource(InputDevice.SOURCE_TOUCHSCREEN);
                check(view.dispatchTouchEvent(down), "camera consumed contact");
                move.addBatch(now, x, y, 1, 1, 0);
                check(move.getHistorySize() == 1 && view.dispatchTouchEvent(move), "camera consumed a batched move");
                check(probe.cameraX > .42f && probe.cameraY == 0,
                        "out-and-back camera batch turns in the latest direction");
                check(view.dispatchTouchEvent(up) && probe.isNeutral(), "camera release immediately returns to neutral");
            } finally {
                down.recycle();
                move.recycle();
                up.recycle();
            }
        });
    }

    private void verifyActionLayout(TouchControlsView view, Probe probe) throws Exception {
        onMain(() -> {
            RectF grip = view.controlBounds(TouchInputState.R1);
            RectF action = view.controlBounds(TouchInputState.CIRCLE);
            RectF attack = view.controlBounds(TouchInputState.SQUARE);
            RectF agro = view.controlBounds(TouchInputState.CROSS);
            RectF jump = view.controlBounds(TouchInputState.TRIANGLE);
            check(grip.centerY() < action.centerY() && action.centerY() < attack.centerY()
                            && attack.centerY() < agro.centerY() && agro.centerY() < jump.centerY(),
                    "default action buttons are out of order from top to bottom");
            check(agro.centerX() < action.centerX() && action.centerX() < jump.centerX()
                            && jump.centerX() < attack.centerX() && attack.centerX() < grip.centerX(),
                    "default action buttons are out of order from left to right");
            int[] buttons = {TouchInputState.R1, TouchInputState.CIRCLE, TouchInputState.SQUARE,
                    TouchInputState.CROSS, TouchInputState.TRIANGLE};
            TouchSequence touch = new TouchSequence(view);
            for (int button : buttons) {
                Contact contact = Contact.at(12, view.controlBounds(button));
                touch.send(MotionEvent.ACTION_DOWN, contact);
                check(probe.buttons == button, "action button sent the wrong input: " + button);
                touch.send(MotionEvent.ACTION_UP, contact);
                check(probe.isNeutral(), "action button left its input held: " + button);
            }
        });
    }

    private static void verifyResponsiveHud(Activity activity, SharedPreferences preferences) {
        Probe probe = new Probe();
        check(preferences.edit().putFloat("scale", 1.3f).putFloat("jump-x", .73f).putFloat("jump-y", .71f)
                        .commit(),
                "could not seed the normalized jump position");
        TouchControlsView hud = new TouchControlsView(LauncherLanguage.localized(activity, "es"), preferences);
        hud.setListener(probe);
        Rect[] windows = {new Rect(0, 0, 1600, 640), new Rect(0, 0, 620, 390)};
        Rect[] safeAreas = {new Rect(96, 16, 1580, 600), new Rect(0, 28, 566, 368)};
        int[] buttons = {0, TouchInputState.L1, TouchInputState.LEFT, TouchInputState.RIGHT, TouchInputState.R1,
                TouchInputState.TRIANGLE, TouchInputState.SQUARE, TouchInputState.CIRCLE, TouchInputState.CROSS,
                TouchInputState.MAP};
        float lastDiameter = Float.POSITIVE_INFINITY;
        for (int i = 0; i < windows.length; i++) {
            Rect frame = windows[i];
            Rect safe = safeAreas[i];
            hud.layout(0, 0, frame.width(), frame.height());
            hud.setSafeBounds(safe);
            for (int button : buttons) checkSafeCircle(safe, hud.controlBounds(button));
            checkSafeCircle(safe, hud.menuBounds());
            checkSafeCircle(safe, hud.dpadBounds());
            RectF jump = hud.controlBounds(TouchInputState.TRIANGLE);
            check(near(jump.centerX(), safe.left + safe.width() * .73f)
                            && near(jump.centerY(), safe.top + safe.height() * .71f),
                    "custom control did not keep its position in the safe area");
            check(jump.width() < lastDiameter, "control size did not follow the available short side");
            lastDiameter = jump.width();

            TouchSequence touch = new TouchSequence(hud);
            Contact grip = Contact.at(6, hud.controlBounds(TouchInputState.R1));
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.buttons == TouchInputState.R1, "resized hit box did not match its glyph");
            hud.setSafeBounds(new Rect(safe.left + 1, safe.top, safe.right, safe.bottom));
            check(probe.isNeutral(), "inset change left the old touch input active");
        }
        hud.setSafeBounds(new Rect());
        check(hud.menuBounds().isEmpty(), "fully obscured HUD still has a hit box");
        hud.resetSettings();
    }

    private static void checkSafeCircle(Rect safe, RectF bounds) {
        check(bounds.width() > 0 && near(bounds.width(), bounds.height()),
                "touch control was stretched: " + bounds);
        check(bounds.left >= safe.left && bounds.top >= safe.top
                        && bounds.right <= safe.right && bounds.bottom <= safe.bottom,
                "touch control is outside of the safe area: " + bounds);
    }

    private static void verifyResponsiveMenu(Activity activity) {
        Configuration config = new Configuration();
        config.fontScale = 2f;
        Context largeText = activity.createConfigurationContext(config);
        int[] presses = new int[2];
        GameMenu.MenuPanel menu = new GameMenu.MenuPanel(largeText);
        menu.back.setOnClickListener(view -> presses[0]++);
        menu.resume.setOnClickListener(view -> presses[1]++);
        menu.showPage("Configurações de áudio e vídeo", false, "Voltar", "Retomar jogo");
        for (int i = 0; i < 8; i++) {
            Button option = new Button(largeText);
            option.setText("Opção de exibição em tela cheia " + i);
            menu.entries.addView(option);
        }
        int width = LauncherScreen.dp(largeText, 370);
        int roomyHeight = LauncherScreen.dp(largeText, 700);
        int shortHeight = LauncherScreen.dp(largeText, 240);
        measureMenu(menu, width, roomyHeight);
        check(menu.title.getParent() == menu, "roomy menus lost the fixed title");
        measureMenu(menu, width, shortHeight);
        check(menu.title.getParent() == menu.scroll.getChildAt(0), "short menus cannot scroll the title");
        check(menu.getHeight() <= shortHeight && menu.scroll.getHeight() > 0,
                "large type consumed the compact menu viewport");
        check(menu.resume.getLineCount() > 0 && menu.resume.getHeight() >= menu.resume.getLineHeight(),
                "resume control text was clipped");
        check(menu.resume.performClick() && menu.back.performClick() && presses[0] == 1 && presses[1] == 1,
                "compact menu navigation did not activate");
        menu.scroll.scrollTo(0, menu.entries.getHeight());
        check(menu.scroll.getScrollY() > 0, "compact menu settings are not scrollable");
        measureMenu(menu, width, roomyHeight);
        check(menu.title.getParent() == menu && menu.entries.getChildCount() == 8,
                "expanding the menu did not retain the current page");
    }

    private static void measureMenu(GameMenu.MenuPanel menu, int width, int height) {
        menu.setViewport(width, height);
        menu.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.AT_MOST));
        menu.layout(0, 0, menu.getMeasuredWidth(), menu.getMeasuredHeight());
    }

    private void verifyReadableLabels(TouchControlsView view) throws Exception {
        onMain(() -> {
            Bitmap image = Bitmap.createBitmap(view.getWidth(), view.getHeight(), Bitmap.Config.ARGB_8888);
            try {
                view.draw(new android.graphics.Canvas(image));
                RectF bounds = view.controlBounds(TouchInputState.R1);
                float radius = bounds.width() / 2;
                int minimum = image.getWidth();
                int maximum = -1;
                for (int y = (int) (bounds.centerY() + radius * .28f);
                        y < bounds.centerY() + radius * .73f; y++) {
                    for (int x = (int) (bounds.centerX() - radius * .84f);
                            x < bounds.centerX() + radius * .84f; x++) {
                        int color = image.getPixel(x, y);
                        if (android.graphics.Color.red(color) > 170
                                && android.graphics.Color.green(color) > 150
                                && android.graphics.Color.blue(color) > 120) {
                            minimum = Math.min(minimum, x);
                            maximum = Math.max(maximum, x);
                        }
                    }
                }
                check(maximum - minimum > radius * .9f,
                        "Grip label collapsed into overlapping glyphs");
            } finally {
                image.recycle();
            }
        });
    }

    private void verifyGameplayControlsToggle(TouchControlsView view, SharedPreferences preferences,
            Probe probe) throws Exception {
        onMain(() -> {
            TouchSequence touch = new TouchSequence(view);
            Contact grip = Contact.at(3, view.controlBounds(TouchInputState.R1));
            Contact menu = Contact.at(9, view.menuBounds());
            Contact camera = new Contact(27, view.getWidth() * .69f, view.getHeight() * .40f);
            check(view.areGameplayControlsEnabled(), "touch controls did not default to enabled");
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.buttons == TouchInputState.R1, "expected grip before disabling controls");
            view.setGameplayControlsEnabled(false);
            check(probe.isNeutral(), "disabling controls left grip pressed");
            touch.send(MotionEvent.ACTION_UP, grip);

            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.isNeutral(), "hidden grip still sent a button press");
            touch.send(MotionEvent.ACTION_UP, grip);
            touch.send(MotionEvent.ACTION_DOWN, camera);
            touch.send(MotionEvent.ACTION_MOVE, camera.offset(view.getHeight() * .035f, 0));
            check(probe.isNeutral(), "hidden controls still sent a camera gesture");
            touch.send(MotionEvent.ACTION_UP, camera);

            verifyHiddenGameplayControls(view, grip, menu);
            view.setEditing(true);
            Contact movedGrip = grip.offset(-view.controlBounds(TouchInputState.R1).width() * .35f, 0);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            touch.send(MotionEvent.ACTION_MOVE, movedGrip);
            touch.send(MotionEvent.ACTION_UP, movedGrip);
            check(near(view.controlBounds(TouchInputState.R1).centerX(), movedGrip.x) && probe.isNeutral(),
                    "layout editor could not move a hidden gameplay control");
            view.setEditing(false);
            view.resetLayout();
            int menus = probe.menus;
            touch.send(MotionEvent.ACTION_DOWN, menu);
            touch.send(MotionEvent.ACTION_UP, menu);
            check(probe.menus == menus + 1, "touch Menu stopped opening with gameplay controls hidden");
            check(view.performClick() && probe.menus == menus + 2, "accessible Menu action stopped opening");

            TouchControlsView reloaded = new TouchControlsView(view.getContext(), preferences);
            check(!reloaded.areGameplayControlsEnabled(), "hidden controls setting was not restored");
            reloaded.resetSettings();
            check(reloaded.areGameplayControlsEnabled(), "reset did not restore touch controls");
            view.setGameplayControlsEnabled(true);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.buttons == TouchInputState.R1, "enabling controls did not restore touch input");
            touch.send(MotionEvent.ACTION_UP, grip);
            check(probe.isNeutral(), "restored controls left grip pressed");
        });
    }

    private void verifyAutomaticGameplayControls(TouchControlsView view, SharedPreferences preferences,
            Probe probe) throws Exception {
        onMain(() -> {
            check(view.hidesWithController(), "automatic hiding did not default to enabled");
            TouchSequence touch = new TouchSequence(view);
            Contact grip = Contact.at(3, view.controlBounds(TouchInputState.R1));
            Contact menu = Contact.at(9, view.menuBounds());
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.buttons == TouchInputState.R1, "expected grip before connecting a controller");
            view.setPhysicalControllerConnected(true);
            check(probe.isNeutral() && view.areGameplayControlsEnabled(),
                    "connecting a controller left grip pressed or changed manual visibility");
            touch.send(MotionEvent.ACTION_UP, grip);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.isNeutral(), "touch remained active with automatic hiding");
            touch.send(MotionEvent.ACTION_UP, grip);
            verifyHiddenGameplayControls(view, grip, menu);

            int menus = probe.menus;
            touch.send(MotionEvent.ACTION_DOWN, menu);
            touch.send(MotionEvent.ACTION_UP, menu);
            check(probe.menus == menus + 1, "touch Menu stopped opening with a controller connected");

            view.setPhysicalControllerConnected(false);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.buttons == TouchInputState.R1, "disconnecting did not restore touch input");
            touch.send(MotionEvent.ACTION_UP, grip);

            view.setPhysicalControllerConnected(true);
            view.setHideWithController(false);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            view.setPhysicalControllerConnected(false);
            view.setPhysicalControllerConnected(true);
            check(probe.buttons == TouchInputState.R1, "controller change interrupted hybrid play");
            touch.send(MotionEvent.ACTION_UP, grip);

            view.setGameplayControlsEnabled(false);
            view.setPhysicalControllerConnected(false);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            check(probe.isNeutral(), "disconnecting overrode manual hiding");
            touch.send(MotionEvent.ACTION_UP, grip);
            TouchControlsView reloaded = new TouchControlsView(view.getContext(), preferences);
            check(!reloaded.areGameplayControlsEnabled() && !reloaded.hidesWithController(),
                    "manual hiding or automatic hiding opt-out did not persist");
            view.resetSettings();
            check(view.areGameplayControlsEnabled() && view.hidesWithController(),
                    "reset did not restore default visibility settings");
            verifyHiddenMenuButton(view, preferences, probe, menu);
        });
    }

    private void verifyHiddenMenuButton(TouchControlsView view, SharedPreferences preferences, Probe probe,
            Contact menu) {
        check(view.showsMenuButton(), "Menu button did not default to visible");
        view.setShowMenuButton(false);
        Bitmap image = Bitmap.createBitmap(view.getWidth(), view.getHeight(), Bitmap.Config.ARGB_8888);
        try {
            view.draw(new android.graphics.Canvas(image));
            check(image.getPixel((int) menu.x, (int) menu.y) == 0xff293b37, "hidden Menu still drew on the HUD");
        } finally {
            image.recycle();
        }
        TouchSequence touch = new TouchSequence(view);
        int menus = probe.menus;
        touch.send(MotionEvent.ACTION_DOWN, menu);
        touch.send(MotionEvent.ACTION_UP, menu);
        check(probe.menus == menus + 1, "tapping the hidden Menu spot stopped opening the menu");
        check(view.performClick() && probe.menus == menus + 2, "accessible Menu action stopped with Menu hidden");
        check(!new TouchControlsView(view.getContext(), preferences).showsMenuButton(),
                "hidden Menu button did not persist");
        view.resetSettings();
        check(view.showsMenuButton(), "reset did not show the Menu button again");
    }

    private void verifyHiddenGameplayControls(TouchControlsView view, Contact grip, Contact menu) {
        Bitmap image = Bitmap.createBitmap(view.getWidth(), view.getHeight(), Bitmap.Config.ARGB_8888);
        try {
            view.draw(new android.graphics.Canvas(image));
            check(image.getPixel((int) grip.x, (int) grip.y) == 0xff293b37,
                    "hidden grip still drew on the HUD");
            check(image.getPixel((int) menu.x, (int) menu.y) != 0xff293b37,
                    "hiding gameplay controls also hid Menu");
        } finally {
            image.recycle();
        }
    }

    private void verifyButtonGesture(TouchControlsView view, Probe probe) throws Exception {
        onMain(() -> {
            TouchSequence touch = new TouchSequence(view);
            Contact jump = Contact.at(15, view.controlBounds(TouchInputState.TRIANGLE));
            Contact free = new Contact(15, view.getWidth() * .69f, view.getHeight() * .40f);
            touch.send(MotionEvent.ACTION_DOWN, jump);
            check(probe.buttons == TouchInputState.TRIANGLE, "touch on the jump control did not press it");
            touch.send(MotionEvent.ACTION_MOVE, free);
            touch.send(MotionEvent.ACTION_MOVE, free.offset(0, -20));
            check(probe.isNeutral(), "drag starting on a button released it but activated another input");
            touch.send(MotionEvent.ACTION_MOVE, jump);
            check(probe.buttons == TouchInputState.TRIANGLE, "sliding back did not press jump again");
            touch.send(MotionEvent.ACTION_CANCEL, jump);
            check(probe.isNeutral(), "button stayed pressed after cancellation");
        });
    }

    private void verifyMapAndMenu(TouchControlsView view, Probe probe) throws Exception {
        onMain(() -> {
            TouchSequence touch = new TouchSequence(view);
            RectF mapBounds = view.controlBounds(TouchInputState.MAP);
            Contact map = Contact.at(4, mapBounds);
            Contact menu = Contact.at(9, view.menuBounds());
            int menus = probe.menus;
            touch.send(MotionEvent.ACTION_DOWN, map);
            check(probe.buttons == 0x0008, "Map did not send PS2 Start");
            touch.send(MotionEvent.ACTION_UP, map);
            check(probe.isNeutral() && probe.menus == menus, "Map opened the port menu");

            Contact grip = Contact.at(4, view.controlBounds(TouchInputState.R1));
            touch.send(MotionEvent.ACTION_DOWN, grip);
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_DOWN, 1), grip, menu);
            check(probe.buttons == TouchInputState.R1, "Menu sent a guest button");
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_UP, 1), grip, menu);
            check(probe.isNeutral() && probe.menus == menus + 1, "Menu did not open and release guest input");
            touch.send(MotionEvent.ACTION_UP, grip);

            touch.send(MotionEvent.ACTION_DOWN, menu);
            touch.send(MotionEvent.ACTION_MOVE, Contact.at(menu.id, mapBounds));
            touch.send(MotionEvent.ACTION_CANCEL, menu);
            check(probe.isNeutral() && probe.menus == menus + 1, "Cancelled Menu gesture activated a control");
        });
    }

    private void verifyDpad(TouchControlsView view, Probe probe) throws Exception {
        onMain(() -> {
            RectF bounds = view.dpadBounds();
            Contact center = Contact.at(15, bounds);
            float offset = bounds.width() * .31f;
            Contact[] directions = {center.offset(0, -offset), center.offset(offset, 0),
                    center.offset(0, offset), center.offset(-offset, 0)};
            int[] buttons = {0x0010, 0x0020, 0x0040, 0x0080};
            TouchSequence touch = new TouchSequence(view);
            for (int i = 0; i < buttons.length; i++) {
                touch.send(MotionEvent.ACTION_DOWN, directions[i]);
                check(probe.buttons == buttons[i] && probe.moveX == 0 && probe.moveY == 0,
                        "D-pad did not send the expected digital direction: " + buttons[i]);
                touch.send(MotionEvent.ACTION_UP, directions[i]);
                check(probe.isNeutral(), "D-pad direction remained held after release");
            }

            RectF analog = view.controlBounds(0);
            Contact move = Contact.at(12, analog).offset(-analog.width() * .30f, 0);
            touch.send(MotionEvent.ACTION_DOWN, move);
            check(probe.moveX < -.5f && probe.buttons == 0, "analog stopped sending map movement");
            touch.send(pointerAction(MotionEvent.ACTION_POINTER_DOWN, 1), move, center);
            check(probe.buttons == 0, "D-pad center produced a direction");
            touch.send(MotionEvent.ACTION_MOVE, move, directions[0]);
            check(probe.moveX < -.5f && probe.buttons == buttons[0],
                    "D-pad navigation overrode the analog axes");
            touch.send(MotionEvent.ACTION_MOVE, move, directions[2]);
            check(probe.buttons == buttons[2], "sliding on the D-pad did not replace the previous direction");
            touch.send(MotionEvent.ACTION_MOVE, move, center);
            check(probe.buttons == 0, "sliding back to the D-pad center did not neutralize the direction");
            touch.send(MotionEvent.ACTION_MOVE, move, directions[3]);
            touch.send(MotionEvent.ACTION_CANCEL, move, directions[3]);
            check(probe.isNeutral(), "cancelling the D-pad drag left guest input held");
        });
    }

    private void verifyButtonResize(TouchControlsView view, SharedPreferences preferences, Probe probe)
            throws Exception {
        onMain(() -> {
            RectF before = view.controlBounds(TouchInputState.R1);
            view.setEditing(true);
            TouchSequence touch = new TouchSequence(view);
            Contact grip = Contact.at(20, before);
            touch.send(MotionEvent.ACTION_DOWN, grip);
            touch.send(MotionEvent.ACTION_UP, grip);
            check(view.hasSelection() && view.selectedSize() == 1 && probe.isNeutral(),
                    "editor did not select the tapped control");
            view.setSelectedSize(1.5f);
            RectF larger = view.controlBounds(TouchInputState.R1);
            check(Math.abs(larger.width() - before.width() * 1.5f) < 2, "button size did not change");
            check(preferences.getFloat("grip-size", 0) == 1.5f, "button size was not saved");
            view.setEditing(false);
            check(!view.hasSelection(), "leaving the editor kept the selection");
            view.resetLayout();
            check(near(view.controlBounds(TouchInputState.R1).width(), before.width()),
                    "layout reset did not restore the button size");
        });
    }

    private void verifyLayoutPersistence(Activity activity, TouchControlsView view,
            SharedPreferences preferences, Probe probe) throws Exception {
        RectF defaults = new RectF();
        RectF moved = new RectF();
        RectF menuDefault = new RectF();
        RectF menuMoved = new RectF();
        RectF dpadDefault = new RectF();
        RectF dpadMoved = new RectF();
        onMain(() -> {
            defaults.set(view.controlBounds(TouchInputState.TRIANGLE));
            menuDefault.set(view.menuBounds());
            dpadDefault.set(view.dpadBounds());
            view.setEditing(true);
            check(view.isEditing(), "could not enter edit mode");
            TouchSequence touch = new TouchSequence(view);
            Contact start = Contact.at(25, defaults);
            Contact end = start.offset(-defaults.width() * .5f, -defaults.height() * .65f);
            touch.send(MotionEvent.ACTION_DOWN, start);
            touch.send(MotionEvent.ACTION_MOVE, end);
            touch.send(MotionEvent.ACTION_UP, end);
            check(probe.isNeutral(), "edit gesture pressed a game control");
            moved.set(view.controlBounds(TouchInputState.TRIANGLE));
            check(defaults.centerX() - moved.centerX() > defaults.width() * .4f,
                    "drag did not move jump within the HUD");
            Contact menu = Contact.at(12, menuDefault);
            Contact newMenu = menu.offset(menuDefault.width() * .75f, menuDefault.height() * .50f);
            int menus = probe.menus;
            touch.send(MotionEvent.ACTION_DOWN, menu);
            touch.send(MotionEvent.ACTION_MOVE, newMenu);
            touch.send(MotionEvent.ACTION_UP, newMenu);
            menuMoved.set(view.menuBounds());
            check(menuMoved.centerX() - menuDefault.centerX() > menuDefault.width() * .65f
                            && probe.menus == menus && probe.isNeutral(),
                    "drag did not move Menu without activating it");
            Contact dpad = Contact.at(15, dpadDefault);
            Contact newDpad = dpad.offset(dpadDefault.width() * .50f, 0);
            touch.send(MotionEvent.ACTION_DOWN, dpad);
            touch.send(MotionEvent.ACTION_MOVE, newDpad);
            touch.send(MotionEvent.ACTION_UP, newDpad);
            dpadMoved.set(view.dpadBounds());
            check(near(dpadMoved.centerX(), newDpad.x) && probe.isNeutral(),
                    "drag did not move the D-pad without activating it");
            view.setEditing(false);
            view.setControlScale(1.18f);
            view.setOpacity(.55f);
            view.setCameraSensitivity(1.7f);
            view.setInvertCamera(true, false);
        });

        TouchControlsView reloaded = showHud(activity, preferences, probe);
        onMain(() -> {
            RectF position = reloaded.controlBounds(TouchInputState.TRIANGLE);
            check(near(position.centerX(), moved.centerX()) && near(position.centerY(), moved.centerY()),
                    "new HUD did not restore the edited position");
            check(near(reloaded.menuBounds().centerX(), menuMoved.centerX())
                            && near(reloaded.menuBounds().centerY(), menuMoved.centerY()),
                    "new HUD did not restore the Menu position");
            check(near(reloaded.dpadBounds().centerX(), dpadMoved.centerX())
                            && near(reloaded.dpadBounds().centerY(), dpadMoved.centerY()),
                    "new HUD did not restore the D-pad position");
            check(reloaded.getControlScale() == 1.18f && reloaded.getOpacity() == .55f
                            && reloaded.getCameraSensitivity() == 1.7f && reloaded.isCameraXInverted()
                            && !reloaded.isCameraYInverted(), "new HUD did not restore tuning");
            reloaded.resetLayout();
            check(reloaded.getControlScale() == 1.18f && reloaded.getOpacity() == .55f,
                    "layout reset changed tuning");
            reloaded.resetSettings();
            RectF restored = reloaded.controlBounds(TouchInputState.TRIANGLE);
            check(near(restored.centerX(), defaults.centerX()) && near(restored.centerY(), defaults.centerY())
                    && near(restored.width(), defaults.width()), "full reset did not restore default geometry");
            check(near(reloaded.menuBounds().centerX(), menuDefault.centerX())
                            && near(reloaded.menuBounds().centerY(), menuDefault.centerY()),
                    "full reset did not restore the default Menu position");
            check(near(reloaded.dpadBounds().centerX(), dpadDefault.centerX())
                            && near(reloaded.dpadBounds().centerY(), dpadDefault.centerY()),
                    "full reset did not restore the default D-pad position");
            check(reloaded.getControlScale() == 1 && reloaded.getCameraSensitivity() == 1
                            && !reloaded.isCameraXInverted() && !reloaded.isCameraYInverted(),
                    "full reset did not restore default tuning");
        });
    }

    private String takeScreenshot(Activity activity) throws IOException {
        SystemClock.sleep(700);
        waitForIdleSync();
        // Copy only our app's surface, without notifications or the OEM's
        // animated display-rotation transform.
        Bitmap image = Bitmap.createBitmap(activity.getWindow().getDecorView().getWidth(),
                activity.getWindow().getDecorView().getHeight(), Bitmap.Config.ARGB_8888);
        CountDownLatch copied = new CountDownLatch(1);
        java.util.concurrent.atomic.AtomicInteger copyResult = new java.util.concurrent.atomic.AtomicInteger(-1);
        android.view.PixelCopy.request(activity.getWindow(), image, code -> {
            copyResult.set(code);
            copied.countDown();
        }, new android.os.Handler(android.os.Looper.getMainLooper()));
        try {
            check(copied.await(3, TimeUnit.SECONDS) && copyResult.get() == android.view.PixelCopy.SUCCESS,
                    "app surface screenshot unavailable: " + copyResult.get());
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
            throw new IOException("screenshot interrupted", error);
        }
        File directory = activity.getExternalFilesDir(null);
        File destination = new File(directory == null ? activity.getFilesDir() : directory, "hud-test.png");
        try (FileOutputStream output = new FileOutputStream(destination)) {
            check(image.compress(Bitmap.CompressFormat.PNG, 100, output), "could not encode HUD screenshot");
        } finally {
            image.recycle();
        }
        return destination.getAbsolutePath();
    }

    private void onMain(Runnable check) throws Exception {
        FutureTask<Void> task = new FutureTask<>(check, null);
        runOnMainSync(task);
        try {
            task.get();
        } catch (ExecutionException error) {
            throw new AssertionError("HUD check failed on the UI thread", error.getCause());
        }
    }

    private static int pointerAction(int action, int index) {
        return action | (index << MotionEvent.ACTION_POINTER_INDEX_SHIFT);
    }

    private static boolean near(float a, float b) {
        return Math.abs(a - b) < 1;
    }

    private static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static final class Probe implements TouchControlsView.Listener {
        final CountDownLatch cameraStopped = new CountDownLatch(1);
        int menus;
        int buttons;
        float moveX;
        float moveY;
        float cameraX;
        float cameraY;

        @Override
        public void onInput(int buttons, float moveX, float moveY, float cameraX, float cameraY) {
            boolean cameraWasMoving = this.cameraX != 0 || this.cameraY != 0;
            this.buttons = buttons;
            this.moveX = moveX;
            this.moveY = moveY;
            this.cameraX = cameraX;
            this.cameraY = cameraY;
            if (cameraWasMoving && cameraX == 0 && cameraY == 0 && buttons == TouchInputState.R1 && moveX != 0) {
                cameraStopped.countDown();
            }
        }

        @Override
        public void onMenu() { menus++; }

        boolean isNeutral() {
            return buttons == 0 && moveX == 0 && moveY == 0 && cameraX == 0 && cameraY == 0;
        }
    }

    private static final class TouchSequence {
        private final TouchControlsView view;
        private long downTime;

        TouchSequence(TouchControlsView view) {
            this.view = view;
        }

        void send(int action, Contact... contacts) {
            MotionEvent.PointerProperties[] properties = new MotionEvent.PointerProperties[contacts.length];
            MotionEvent.PointerCoords[] coordinates = new MotionEvent.PointerCoords[contacts.length];
            for (int index = 0; index < contacts.length; index++) {
                Contact contact = contacts[index];
                MotionEvent.PointerProperties pointer = new MotionEvent.PointerProperties();
                pointer.id = contact.id;
                pointer.toolType = MotionEvent.TOOL_TYPE_FINGER;
                properties[index] = pointer;
                MotionEvent.PointerCoords coords = new MotionEvent.PointerCoords();
                coords.x = contact.x;
                coords.y = contact.y;
                coords.pressure = 1;
                coords.size = 1;
                coordinates[index] = coords;
            }
            long now = SystemClock.uptimeMillis();
            if (action == MotionEvent.ACTION_DOWN) {
                downTime = now;
            }
            MotionEvent event = MotionEvent.obtain(downTime, now, action, contacts.length, properties,
                    coordinates, 0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
            try {
                check(view.dispatchTouchEvent(event), "HUD did not consume motion action " + action);
            } finally {
                event.recycle();
            }
        }
    }

    private static final class Contact {
        final int id;
        final float x;
        final float y;

        Contact(int id, float x, float y) {
            this.id = id;
            this.x = x;
            this.y = y;
        }

        static Contact at(int id, RectF bounds) {
            return new Contact(id, bounds.centerX(), bounds.centerY());
        }

        Contact offset(float dx, float dy) {
            return new Contact(id, x + dx, y + dy);
        }
    }
}
