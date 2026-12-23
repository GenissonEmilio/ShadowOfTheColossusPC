package com.genisson.sotc;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.Display;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

public final class NativeGameActivity extends NativeActivity {
    static final String ADAPTIVE_WIDESCREEN = "adaptive_widescreen";
    static final String EXTRA_RECOMP_SESSION = "RL_SESSION";
    static { System.loadLibrary(BuildConfig.PORTABLE ? "SotcBootstrap" : "ps2EntryRunner"); }
    private static native String nativeAttachRunner(String path);
    private static native void nativeSetAchievementSession(String session);
    private static native String nativeAchievementToast();
    private static native String nativeHudStatus();
    public static native boolean nativeHasGame();
    public static native void nativeConfigure(String disc, String bootElf, String saves, String log, int resolutionPercent);
    private static native boolean nativeConfigureTexturePack(String directory, String map);
    public static native void nativeSetInput(int buttons, float moveX, float moveY, float cameraX, float cameraY);
    private static native void nativeSetPromptStyle(int style);
    public static native void nativeReleaseInput();
    public static native void nativePause(boolean paused);
    private static native void nativeSetWidescreen(boolean enabled, float aspect);
    private static native void nativeSetRefreshRate(float hz);
    private static native void nativeSetRendererPreference(int renderer);
    private static native int nativeRendererBackend();
    static native float[] nativeOptionValues();
    static native void nativeApplyOptions(float[] options);
    static native int nativeOptionCapabilities();
    static native String[] nativeStateSlots();
    static native boolean nativeRequestState(int action, int slot);
    private static native int nativeCoopStatus();
    private static native String nativeCoopDetail();
    private static native void nativeCoopLeave();
    private static native boolean nativeTitleMenuVisible();
    // Values of nativeCoopStatus. Sessions start from the game's title menu.
    static final int COOP_OFF = 0, COOP_HOSTING = 1, COOP_HOSTING_GUEST = 2, COOP_CONNECTING = 3, COOP_JOINED = 4;
    private TouchControlsView controls;
    private AndroidController controller;
    private AndroidController.Snapshot touchInput = AndroidController.NEUTRAL;
    private int lastController = -1;
    private int promptStyle = -1;
    private boolean promptStyleBridge = true;
    private View gameOverlay;
    private WindowInsets overlayInsets;
    private AchievementToastView achievementToast;
    private FrameLayout noticeHost;
    private HudStatusView hudStatus;
    private boolean editing;
    private boolean gameAttached;
    private GameMenu menu;
    private boolean overlayAttached;
    private boolean resumed;
    private int requestedRenderer;
    private boolean rendererBridge;
    private boolean rendererReported;
    private SharedPreferences displayPreferences;
    private float surfaceAspect = 16f / 9f;
    private DisplayManager displays;
    private boolean refreshRateSupported;
    private final DisplayManager.DisplayListener refreshListener = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int id) {}
        @Override public void onDisplayRemoved(int id) {}
        @Override public void onDisplayChanged(int id) { updateRefreshRate(); }
    };
    private android.window.OnBackInvokedCallback backCallback;
    private final Runnable reportRenderer = this::reportRendererFallback;
    private final Runnable refreshAchievement = this::refreshAchievementToast;
    private final Runnable refreshStatus = this::refreshHudStatus;
    private final Runnable refreshCoop = this::refreshCoop;
    private boolean coopBridge = true;
    private final Runnable refreshTitleMenu = this::refreshTitleMenu;
    private boolean titleMenuBridge = true;
    private WifiManager.MulticastLock lobbyLock;

    @Override protected void onCreate(Bundle state) {
        Intent intent = getIntent();
        String session = state == null && (intent.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) == 0
                ? intent.getStringExtra(EXTRA_RECOMP_SESSION) : null;
        intent.removeExtra(EXTRA_RECOMP_SESSION);
        String launchLanguage = intent.getStringExtra(LauncherLanguage.EXTRA_LANGUAGE);
        Context labels = LauncherLanguage.localized(this, launchLanguage);
        if (BuildConfig.PORTABLE && !attachRunner()) {
            // NativeActivity still needs its lifecycle. The bootstrap has no
            // callbacks to forward when a portable runner failed to attach.
            super.onCreate(state);
            new AlertDialog.Builder(this).setTitle(labels.getString(R.string.game_start_failed))
                    .setMessage(labels.getString(OnDevicePreparation.isAvailable(this)
                            ? R.string.game_runner_incompatible : R.string.game_player_incompatible))
                    .setPositiveButton(labels.getString(R.string.game_close), (dialog, which) -> finish())
                    .setOnCancelListener(dialog -> finish()).show();
            return;
        }
        displayPreferences = getSharedPreferences("sotc-display", MODE_PRIVATE);
        refreshDisplayMode();
        String disc = intent.getStringExtra("disc");
        if (disc != null) {
            File saves = new File(getFilesDir(), "memcards");
            saves.mkdirs();
            nativeConfigure(disc, new File(disc, DiscImageImporter.BOOT_FILE).getAbsolutePath(),
                    saves.getAbsolutePath(), new File(getFilesDir(), "last-game.log").getAbsolutePath(), 100);
        }
        configureTexturePack(intent.getStringExtra(TexturePack.EXTRA_PACK_ID), labels);
        requestedRenderer = GraphicsRenderer.validated(intent.getIntExtra(
                GraphicsRenderer.EXTRA_RENDERER, GraphicsRenderer.AUTOMATIC));
        try {
            int renderer = requestedRenderer == GraphicsRenderer.VULKAN && !GraphicsRenderer.deviceAdvertisesVulkan(this)
                    ? GraphicsRenderer.OPENGL_ES : requestedRenderer;
            nativeSetRendererPreference(renderer);
            rendererBridge = true;
        } catch (UnsatisfiedLinkError legacyRunner) {
            // The previously prepared runner uses the default OpenGL ES path.
        }
        try {
            nativeSetAchievementSession(session);
        } catch (UnsatisfiedLinkError legacyRunner) {
            // Previously prepared runners can still play through the bootstrap.
        }
        AchievementCatalog achievements = AchievementCatalog.load(this);
        if (!achievements.badges().isEmpty()) {
            try {
                nativeAchievementToast(); // Opt into the Android overlay before native startup.
                achievementToast = new AchievementToastView(this, achievements);
            } catch (UnsatisfiedLinkError legacyRunner) {
                // A previous runner can still draw its own notification.
            }
        }
        try {
            nativeHudStatus(); // Opt in before native startup, so the runtime does not draw this text too.
            hudStatus = new HudStatusView(this);
            hudStatus.setCounterPosition(GameOptions.fpsPosition(this));
        } catch (UnsatisfiedLinkError legacyRunner) {
            // A previous runner draws its own counter and messages.
        }
        GameOptions options = new GameOptions(this, rendererBridge);
        super.onCreate(state);
        gameAttached = true;
        refreshRateSupported = options.supported();
        updateRefreshRate();
        if (refreshRateSupported) {
            displays = getSystemService(DisplayManager.class);
            if (displays != null) {
                displays.registerDisplayListener(refreshListener, new Handler(getMainLooper()));
            }
        }
        if (android.os.Build.VERSION.SDK_INT >= 33) {
            backCallback = this::menuAction;
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, backCallback);
        }
        configureGameWindow();
        controls = new TouchControlsView(labels);
        setPromptStyle(ControllerMapping.PROMPT_PLAYSTATION);
        controller = new AndroidController(this, this::controllerInputChanged, this::setPromptStyle);
        gameOverlay = achievementToast == null && hudStatus == null ? controls : buildOverlay();
        menu = new GameMenu(this, controls, options, displayPreferences, launchLanguage,
                this::refreshDisplayMode, this::editControls, () -> {
                    releaseInputs();
                    controller.reloadProfiles();
                    updatePauseState();
                    updateSystemBars();
                });
        controls.setListener(new TouchControlsView.Listener() {
            @Override public void onInput(int buttons, float mx, float my, float cx, float cy) {
                AndroidController.Snapshot next = new AndroidController.Snapshot(buttons, mx, my, cx, cy, 0, 0);
                if (gameplayInputEnabled() && next.promptActivitySince(touchInput)) {
                    setPromptStyle(ControllerMapping.PROMPT_PLAYSTATION);
                }
                touchInput = next;
                sendInputs();
            }
            @Override public void onMenu() {
                menuAction();
            }
        });
        controls.setPhysicalControllerConnected(controller.hasConnectedController());
        gameOverlay.setOnApplyWindowInsetsListener((view, insets) -> {
            overlayInsets = insets;
            updateOverlayBounds();
            return insets;
        });
        gameOverlay.addOnLayoutChangeListener((view, left, top, right, bottom,
                oldLeft, oldTop, oldRight, oldBottom) -> updateOverlayBounds());
        // NativeActivity owns its surface and input queue. The attached panel
        // gives the HUD its own drawable surface and Java touch dispatch.
        getWindow().getDecorView().post(this::attachOverlay);
    }

    private void configureTexturePack(String id, Context labels) {
        if (id == null) return;
        var folder = TexturePack.directory(TexturePack.root(getFilesDir()), id);
        if (folder != null) {
            var map = folder.resolve(TexturePack.MAP);
            try {
                if (nativeConfigureTexturePack(folder.toString(),
                        Files.isRegularFile(map, java.nio.file.LinkOption.NOFOLLOW_LINKS)
                                ? map.toString() : "")) return;
            } catch (UnsatisfiedLinkError oldRunner) {
                // A previously prepared runner can keep using original textures.
                Toast.makeText(this, labels.getText(R.string.launcher_textures_old_runner), Toast.LENGTH_LONG).show();
                return;
            }
        }
        Toast.makeText(this, labels.getText(R.string.launcher_textures_import_failed), Toast.LENGTH_LONG).show();
    }

    private void attachOverlay() {
        if (isFinishing() || isDestroyed()) return;
        WindowManager.LayoutParams params = new WindowManager.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.TYPE_APPLICATION_PANEL,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
                PixelFormat.TRANSLUCENT);
        params.token = getWindow().getDecorView().getWindowToken();
        params.gravity = Gravity.TOP | Gravity.START;
        params.layoutInDisplayCutoutMode = cutoutMode();
        if (Build.VERSION.SDK_INT >= 30) params.setFitInsetsTypes(0);
        getWindowManager().addView(gameOverlay, params);
        overlayAttached = true;
    }

    private View buildOverlay() {
        FrameLayout overlay = new FrameLayout(this);
        overlay.addView(controls, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        noticeHost = new FrameLayout(this);
        if (hudStatus != null) noticeHost.addView(hudStatus, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        if (achievementToast != null) noticeHost.addView(achievementToast, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL));
        overlay.addView(noticeHost, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        return overlay;
    }

    private void updateOverlayBounds() {
        int width = gameOverlay.getWidth();
        int height = gameOverlay.getHeight();
        if (width <= 0 || height <= 0) return;
        Rect safe = GameWindowInsets.safeBounds(width, height, overlayInsets);
        controls.setSafeBounds(safe);
        if (noticeHost != null) {
            int margin = LauncherScreen.dp(this, 14);
            int sideMargin = Math.min(margin, safe.width() / 2);
            noticeHost.setPadding(safe.left + sideMargin, safe.top + margin,
                    width - safe.right + sideMargin,
                    height - safe.bottom + LauncherScreen.dp(this, 6));
        }
        menu.onViewportChanged();
    }

    private void refreshAchievementToast() {
        achievementToast.display(nativeAchievementToast(), menu.labels());
        achievementToast.postDelayed(refreshAchievement, 500);
    }

    private void refreshHudStatus() {
        if (hudStatus == null) return;
        hudStatus.removeCallbacks(refreshStatus);
        hudStatus.display(nativeHudStatus());
        if (resumed) hudStatus.postDelayed(refreshStatus, 500);
    }

    /** Older prepared runners draw the counter themselves, always in the same place. */
    boolean canMoveFps() { return hudStatus != null; }

    void moveFps(FpsPosition position) {
        GameOptions.storeFpsPosition(this, position);
        hudStatus.setCounterPosition(position);
    }

    private void updateAchievementToast(boolean paused) {
        if (achievementToast == null) return;
        achievementToast.removeCallbacks(refreshAchievement);
        if (paused) achievementToast.display(null, menu.labels());
        else refreshAchievementToast();
    }

    private boolean attachRunner() {
        try {
            File runner = OnDevicePreparation.installedRunner(this);
            if (runner == null) runner = new PlayerPackage(getFilesDir()).installedRunner();
            if (runner != null && getIntent().getStringExtra("disc") != null) {
                String error = nativeAttachRunner(runner.getCanonicalPath());
                if (error == null) return true;
                Log.e("SOTC", "Could not attach the imported runner: " + error);
            }
        } catch (IOException | LinkageError | RuntimeException error) {
            Log.e("SOTC", "Could not attach the imported runner", error);
        }
        return false;
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        // Continuing a game keeps its existing native session.
        intent.removeExtra(EXTRA_RECOMP_SESSION);
        setIntent(intent);
        if (menu != null) menu.setLaunchLanguage(intent.getStringExtra(LauncherLanguage.EXTRA_LANGUAGE));
    }

    /** The LAN multiplayer session, one of the COOP_ values; COOP_OFF with an older runner. */
    int coopStatus() {
        if (!coopBridge) return COOP_OFF;
        try {
            return nativeCoopStatus();
        } catch (UnsatisfiedLinkError legacyRunner) {
            coopBridge = false;
            return COOP_OFF;
        }
    }

    /** The other player's name once connected, otherwise this device's address. */
    String coopDetail() {
        try {
            String detail = coopBridge ? nativeCoopDetail() : null;
            return detail != null ? detail : "";
        } catch (UnsatisfiedLinkError legacyRunner) {
            coopBridge = false;
            return "";
        }
    }

    void leaveCoop() {
        try {
            if (coopBridge) nativeCoopLeave();
        } catch (UnsatisfiedLinkError legacyRunner) {
            coopBridge = false;
        }
        holdLobbyLock(false);
    }

    private void refreshCoop() {
        View decor = getWindow().getDecorView();
        decor.removeCallbacks(refreshCoop);
        int status = coopStatus();
        holdLobbyLock(status == COOP_HOSTING);
        if (resumed && coopBridge) decor.postDelayed(refreshCoop, 1000);
    }

    // On the title menu the HUD keeps only the D-pad, confirm, back and Menu,
    // so gameplay buttons do not cover the menu rows.
    private void refreshTitleMenu() {
        View decor = getWindow().getDecorView();
        decor.removeCallbacks(refreshTitleMenu);
        if (!titleMenuBridge || controls == null) return;
        if (!editing && (menu == null || !menu.isShowing())) {
            try {
                controls.setMenuMode(nativeTitleMenuVisible());
            } catch (UnsatisfiedLinkError legacyRunner) {
                titleMenuBridge = false;
                controls.setMenuMode(false);
                return;
            }
        }
        if (resumed) decor.postDelayed(refreshTitleMenu, 250);
    }

    // Many phones drop Wi-Fi broadcasts unless an app holds a multicast lock.
    // A waiting host needs them to answer the LAN Lobby of the other player.
    private void holdLobbyLock(boolean hold) {
        if (hold && lobbyLock == null) {
            WifiManager wifi = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wifi == null) return;
            try {
                lobbyLock = wifi.createMulticastLock("sotc-lan-lobby");
                lobbyLock.setReferenceCounted(false);
                lobbyLock.acquire();
            } catch (RuntimeException unavailable) {
                Log.w("SOTC", "Could not hold the Wi-Fi multicast lock", unavailable);
                lobbyLock = null;
            }
        } else if (!hold && lobbyLock != null) {
            if (lobbyLock.isHeld()) lobbyLock.release();
            lobbyLock = null;
        }
    }

    int activeRenderer() {
        return rendererBridge ? GraphicsRenderer.validated(nativeRendererBackend()) : GraphicsRenderer.OPENGL_ES;
    }

    int requestedRenderer() { return requestedRenderer; }

    private void reportRendererFallback() {
        if (!resumed || rendererReported || requestedRenderer != GraphicsRenderer.VULKAN) return;
        int active = activeRenderer();
        if (active == GraphicsRenderer.AUTOMATIC) {
            getWindow().getDecorView().postDelayed(reportRenderer, 500);
            return;
        }
        rendererReported = true;
        if (active == GraphicsRenderer.OPENGL_ES) {
            Context labels = LauncherLanguage.localized(this, getIntent().getStringExtra(LauncherLanguage.EXTRA_LANGUAGE));
            Toast.makeText(this, labels.getText(R.string.game_renderer_vulkan_fallback), Toast.LENGTH_LONG).show();
        }
    }

    private static int cutoutMode() {
        return Build.VERSION.SDK_INT >= 30
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
    }

    private void configureGameWindow() {
        Window window = getWindow();
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams params = window.getAttributes();
        params.layoutInDisplayCutoutMode = cutoutMode();
        // A 90-144 Hz panel would show each game picture several times and
        // keep the GPU and display at full rate. 60 Hz is enough.
        params.preferredDisplayModeId = preferredDisplayMode();
        window.setAttributes(params);
        if (Build.VERSION.SDK_INT >= 30) window.setDecorFitsSystemWindows(false);
        if (Build.VERSION.SDK_INT < 35) {
            window.setStatusBarColor(Color.TRANSPARENT);
            window.setNavigationBarColor(Color.TRANSPARENT);
        }
        updateSystemBars();
    }

    private int preferredDisplayMode() {
        Display display = Build.VERSION.SDK_INT >= 30 ? getDisplay() : getWindowManager().getDefaultDisplay();
        if (display == null) return 0;
        Display.Mode current = display.getMode();
        Display.Mode[] modes = display.getSupportedModes();
        int[] widths = new int[modes.length], heights = new int[modes.length];
        float[] rates = new float[modes.length];
        for (int i = 0; i < modes.length; ++i) {
            widths[i] = modes[i].getPhysicalWidth();
            heights[i] = modes[i].getPhysicalHeight();
            rates[i] = modes[i].getRefreshRate();
        }
        int index = DisplayPacing.preferredMode(widths, heights, rates,
                current.getPhysicalWidth(), current.getPhysicalHeight());
        return index < 0 ? 0 : modes[index].getModeId();
    }

    @Override public void onWindowAttributesChanged(WindowManager.LayoutParams params) {
        // Older prepared runners still request a fullscreen flag in raylib. This
        // window's inset controller (or the legacy UI flags) controls visibility.
        if (gameAttached) params.flags &= ~WindowManager.LayoutParams.FLAG_FULLSCREEN;
        super.onWindowAttributesChanged(params);
    }

    private void updateSystemBars() {
        Window window = getWindow();
        boolean immersive = !isInMultiWindowMode();
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController controller = window.getInsetsController();
            if (controller == null) return;
            int bars = WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars();
            if (immersive) {
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(bars);
            } else {
                controller.show(bars);
            }
        } else {
            int flags = View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE;
            if (immersive) {
                flags |= View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY;
            }
            window.getDecorView().setSystemUiVisibility(flags);
        }
    }

    private void updateSurfaceAspect(int width, int height) {
        if (displayPreferences == null) return;
        if (width > 0 && height > 0) {
            float aspect = (float) width / height;
            if (surfaceAspect != aspect) {
                surfaceAspect = aspect;
                refreshDisplayMode();
            }
        }
    }

    private void refreshDisplayMode() {
        nativeSetWidescreen(displayPreferences.getBoolean(ADAPTIVE_WIDESCREEN, true), surfaceAspect);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        Rect frame = holder.getSurfaceFrame();
        updateSurfaceAspect(frame.width(), frame.height());
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                holder.getSurface().setFrameRate(DisplayPacing.GAME_HZ,
                        android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
            } catch (RuntimeException ignored) {
                // The display mode request above still applies.
            }
        }
        super.surfaceCreated(holder);
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        updateSurfaceAspect(width, height);
        super.surfaceChanged(holder, format, width, height);
    }

    private void updateRefreshRate() {
        if (!refreshRateSupported) return;
        Display display = Build.VERSION.SDK_INT >= 30 ? getDisplay() : getWindowManager().getDefaultDisplay();
        if (display == null) return;
        try {
            nativeSetRefreshRate(display.getRefreshRate());
        } catch (UnsatisfiedLinkError legacyRunner) {
            refreshRateSupported = false;
        }
    }

    private void menuAction() {
        if (editing) {
            editing = false;
            controls.setEditing(false);
            updatePauseState();
        } else {
            showMenu();
        }
    }

    private void editControls() {
        editing = true;
        releaseInputs();
        controls.setEditing(true);
        updatePauseState();
    }

    private void showMenu() {
        if (controls == null || isFinishing() || isDestroyed() || (menu != null && menu.isShowing())) return;
        releaseInputs();
        nativePause(true);
        updateAchievementToast(true);
        menu.show();
    }

    private void updatePauseState() {
        boolean paused = !resumed || editing || (menu != null && menu.isShowing());
        nativePause(paused);
        updateAchievementToast(paused);
    }

    private boolean gameplayInputEnabled() {
        return gameAttached && resumed && hasWindowFocus() && !editing && (menu == null || !menu.isShowing());
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (gameplayInputEnabled() && controller != null) {
            if (event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_MODE && AndroidController.isController(event.getDevice())) {
                if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) menuAction();
                return true;
            }
            if (controller.onKey(event)) return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (gameplayInputEnabled() && controller != null && controller.onMotion(event)) return true;
        return super.dispatchGenericMotionEvent(event);
    }

    private void controllerInputChanged() {
        if (controller == null) return;
        if (lastController >= 0 && !controller.hasDevice(lastController)) nativeReleaseInput();
        lastController = controller.activeDeviceId();
        controls.setPhysicalControllerConnected(controller.hasConnectedController());
        sendInputs();
    }

    private void setPromptStyle(int style) {
        if (!promptStyleBridge || promptStyle == style) return;
        try {
            nativeSetPromptStyle(style);
            promptStyle = style;
        } catch (UnsatisfiedLinkError legacyRunner) {
            promptStyleBridge = false;
        }
    }

    private void sendInputs() {
        if (!gameplayInputEnabled() || controller == null) return;
        AndroidController.Snapshot physical = controller.activeSnapshot();
        boolean movingByTouch = touchInput.lx != 0 || touchInput.ly != 0;
        boolean cameraByTouch = touchInput.rx != 0 || touchInput.ry != 0;
        nativeSetInput(touchInput.buttons | physical.buttons,
                movingByTouch ? touchInput.lx : physical.lx, movingByTouch ? touchInput.ly : physical.ly,
                cameraByTouch ? touchInput.rx : -physical.rx, cameraByTouch ? touchInput.ry : physical.ry);
    }

    private void releaseInputs() {
        if (controls != null) controls.releaseAll();
        touchInput = AndroidController.NEUTRAL;
        lastController = -1;
        if (controller != null) controller.clearInput();
        if (gameAttached) nativeReleaseInput();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!gameAttached) return;
        if (!focused) releaseInputs();
        else if (resumed) {
            if (controller != null) controller.reloadProfiles();
            updateSystemBars();
        }
    }

    @Override public void onMultiWindowModeChanged(boolean inMultiWindowMode, Configuration newConfig) {
        super.onMultiWindowModeChanged(inMultiWindowMode, newConfig);
        if (gameAttached) updateSystemBars();
    }

    @Override public void onConfigurationChanged(Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        if (overlayAttached) {
            gameOverlay.requestApplyInsets();
            updateOverlayBounds();
        }
    }
    @Override protected void onPause() {
        resumed = false;
        getWindow().getDecorView().removeCallbacks(reportRenderer);
        getWindow().getDecorView().removeCallbacks(refreshCoop);
        getWindow().getDecorView().removeCallbacks(refreshTitleMenu);
        if (hudStatus != null) hudStatus.removeCallbacks(refreshStatus);
        holdLobbyLock(false);
        releaseInputs();
        if (gameAttached) {
            updatePauseState();
        }
        super.onPause();
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        if (gameAttached) {
            updateSystemBars();
            updatePauseState();
            reportRendererFallback();
            refreshCoop();
            refreshTitleMenu();
            refreshHudStatus();
        }
    }
    @Override public void onBackPressed() {
        if (gameAttached) menuAction();
        else super.onBackPressed();
    }
    @Override protected void onDestroy() {
        resumed = false;
        if (achievementToast != null) achievementToast.removeCallbacks(refreshAchievement);
        if (hudStatus != null) hudStatus.removeCallbacks(refreshStatus);
        getWindow().getDecorView().removeCallbacks(refreshCoop);
        getWindow().getDecorView().removeCallbacks(refreshTitleMenu);
        holdLobbyLock(false);
        if (displays != null) displays.unregisterDisplayListener(refreshListener);
        if (menu != null) menu.dispose();
        releaseInputs();
        if (controller != null) controller.close();
        if (overlayAttached) {
            getWindowManager().removeViewImmediate(gameOverlay);
            overlayAttached = false;
        }
        if (android.os.Build.VERSION.SDK_INT >= 33 && backCallback != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(backCallback);
        }
        super.onDestroy();
        // Each game session has its own process. NativeActivity has already joined
        // the game thread here; release its global caches before the next session.
        // Android may destroy this Activity without finish(). A recreated session
        // must also get fresh native globals and hook tables in a new process.
        android.os.Process.killProcess(android.os.Process.myPid());
    }
}
