package com.genisson.sotc;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RecordingCanvas;
import android.graphics.Rect;
import android.graphics.RenderNode;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.Build;
import android.os.SystemClock;
import android.util.TypedValue;
import android.view.MotionEvent;
import android.view.View;

public final class TouchControlsView extends View {
    public interface Listener {
        void onInput(int buttons, float moveX, float moveY, float cameraX, float cameraY);
        void onMenu();
    }

    /** Notified while the layout editor selects or resizes a control. */
    interface EditorListener {
        void onEditorSelectionChanged();
    }

    // Light, translucent glass controls: a thin white outline over a faint
    // dark wash so they stay readable on bright scenery without looking heavy.
    private static final int WASH = 0x3a000000;
    private static final int OUTLINE = 0xebffffff;
    private static final int INNER = 0x59ffffff;
    private static final int PRESSED_FILL = 0x5cffffff;
    private static final int KNOB = 0x33ffffff;
    private static final int GLYPH = 0xffffffff;
    private static final int GLYPH_PRESSED = 0xffffffff;
    private static final int SELECTED = 0xffffe2a8;
    private static final int LABEL_SHADOW = 0xa6000000;
    private static final float MIN_SIZE = .6f;
    private static final float MAX_SIZE = 1.8f;
    private static final float SWORD_TIP_Y = -.40f;
    private static final float SWORD_GLOW_RADIUS = .32f;
    private static final float DEFAULT_SCALE = 1;
    private static final float DEFAULT_OPACITY = .73f;
    private static final float DEFAULT_CAMERA_SENSITIVITY = 1;

    private final TouchInputState input = new TouchInputState();
    private final SharedPreferences preferences;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final Rect safeBounds = new Rect();
    private final Rect textBounds = new Rect();
    private final Shader swordGlow = new RadialGradient(0, SWORD_TIP_Y, SWORD_GLOW_RADIUS,
            0xd9ffffff, 0x00ffffff, Shader.TileMode.CLAMP);
    private final Typeface labelTypeface = Typeface.create("sans-serif-medium", Typeface.NORMAL);

    private final Control movement = new Control("movement", 0, 0, .225f, .71f, .153f);
    private final Control dpad = new Control("dpad", 0, 0, .365f, .265f, .106f);
    private final Control menu = new Control("pause", R.string.hud_menu, 0, .095f, .091f, .060f);
    private final Control[] controls = {
        movement,
        new Control("focus", R.string.hud_focus, TouchInputState.L1, .145f, .36f, .070f),
        new Control("weapon-left", R.string.hud_weapon, TouchInputState.LEFT, .405f, .885f, .065f),
        new Control("weapon-right", R.string.hud_weapon, TouchInputState.RIGHT, .592f, .885f, .065f),
        new Control("grip", R.string.hud_grip, TouchInputState.R1, -.177f, .473f, .081f),
        new Control("jump", R.string.hud_jump, TouchInputState.TRIANGLE, -.291f, .893f, .078f),
        new Control("attack", R.string.hud_attack, TouchInputState.SQUARE, -.205f, .701f, .076f),
        new Control("action", R.string.hud_action, TouchInputState.CIRCLE, -.392f, .619f, .076f),
        new Control("agro", R.string.hud_agro, TouchInputState.CROSS, -.511f, .819f, .076f),
        new Control("map", R.string.hud_map, TouchInputState.MAP, -.095f, .091f, .060f),
        dpad
    };

    private final Runnable cameraIdle = this::onCameraIdle;
    private String menuDescription;
    private String editorDrag;
    private String editorFinish;
    private float editorDragSize;
    private float editorFinishSize;
    private Listener listener;
    private RenderNode staticLayer;
    private boolean staticDirty = true;
    private EditorListener editorListener;
    private Control selected;
    private boolean preview;
    private int pinchPointer = -1;
    private float pinchStartDistance;
    private float pinchStartSize;
    private float controlScale;
    private float opacity;
    private float cameraSensitivity;
    private boolean invertCameraX;
    private boolean invertCameraY;
    private boolean gameplayControlsEnabled;
    private boolean hideWithController;
    private boolean physicalControllerConnected;
    private boolean showMenuButton;
    private boolean menuMode;
    private boolean editing;
    private boolean editorFinishHint = true;
    private boolean cameraIdlePosted;
    private boolean touchSequence;
    private int menuPointer = -1;
    private float menuDownX;
    private float menuDownY;
    private int dragPointer = -1;
    private Control dragControl;
    private float dragOffsetX;
    private float dragOffsetY;
    private boolean hasSafeBounds;
    private float safeLeft;
    private float safeTop;
    private float safeRight;
    private float safeBottom;
    private float shortSide;
    private int drawnButtons;
    private float drawnMoveX;
    private float drawnMoveY;
    private float sentCameraX;
    private float sentCameraY;

    public TouchControlsView(Context context) {
        this(context, preferences(context));
    }

    // The launcher and the game run in different processes and both edit this
    // layout, so reload the file whenever a screen opens instead of trusting
    // a process-wide cache that the other process may have made stale.
    @SuppressWarnings("deprecation")
    static SharedPreferences preferences(Context context) {
        return context.getSharedPreferences("sotc-touch-controls",
                Context.MODE_PRIVATE | Context.MODE_MULTI_PROCESS);
    }

    TouchControlsView(Context context, SharedPreferences preferences) {
        super(context);
        this.preferences = preferences;
        readSettings();
        setClickable(true);
        setLabels(context);
    }

    private void readSettings() {
        controlScale = clamp(preferences.getFloat("scale", DEFAULT_SCALE), .7f, 1.3f, DEFAULT_SCALE);
        opacity = clamp(preferences.getFloat("opacity", DEFAULT_OPACITY), .2f, 1, DEFAULT_OPACITY);
        cameraSensitivity = clamp(preferences.getFloat("sensitivity", DEFAULT_CAMERA_SENSITIVITY),
                .35f, 2.5f, DEFAULT_CAMERA_SENSITIVITY);
        invertCameraX = preferences.getBoolean("invert-camera-x", false);
        invertCameraY = preferences.getBoolean("invert-camera-y", false);
        gameplayControlsEnabled = preferences.getBoolean("gameplay-controls-enabled", true);
        hideWithController = preferences.getBoolean("hide-with-controller", true);
        showMenuButton = preferences.getBoolean("show-menu-button", true);
        input.configureCamera(cameraSensitivity, invertCameraX, invertCameraY);
        for (Control control : controls) restoreControlPosition(control);
        restoreControlPosition(menu);
    }

    /** Picks up changes another view of the same preferences saved (launcher editor, menu). */
    void reloadSettings() {
        releaseAll();
        readSettings();
        layoutControls();
    }

    private void restoreControlPosition(Control control) {
        control.savedX = clamp(preferences.getFloat(control.key + "-x", Float.NaN), 0, 1, Float.NaN);
        control.savedY = clamp(preferences.getFloat(control.key + "-y", Float.NaN), 0, 1, Float.NaN);
        control.size = clamp(preferences.getFloat(control.key + "-size", 1), MIN_SIZE, MAX_SIZE, 1);
    }

    void setLabels(Context labels) {
        menuDescription = labels.getString(R.string.hud_menu_description);
        editorDrag = labels.getString(R.string.hud_editor_drag);
        editorFinish = labels.getString(R.string.hud_editor_finish);
        setControlLabel(menu, labels);
        for (Control control : controls) {
            if (control.button == TouchInputState.CROSS) control.menuLabel = labels.getString(R.string.hud_confirm);
            if (control.button == TouchInputState.CIRCLE) control.menuLabel = labels.getString(R.string.hud_back);
            if (control.label != 0) setControlLabel(control, labels);
        }
        updateEditorTextSizes();
        setContentDescription(editing ? editorFinish : menuDescription);
        redraw();
    }

    private void setControlLabel(Control control, Context labels) {
        control.localizedLabel = labels.getString(control.label);
        updateLabelSize(control);
    }

    private void updateLabelSize(Control control) {
        control.labelSize = labelSize(control, control.localizedLabel);
        control.labelBaseline = labelBaseline(control, control.localizedLabel, control.labelSize);
        if (control.menuLabel != null) {
            control.menuLabelSize = labelSize(control, control.menuLabel);
            control.menuLabelBaseline = labelBaseline(control, control.menuLabel, control.menuLabelSize);
        }
    }

    private float labelSize(Control control, String text) {
        float radius = control.radius;
        float preferred = Math.max(radius * .40f, textPixels(12.5f));
        return fitText(text, Math.min(preferred, radius * .52f), radius * 1.50f, radius * .46f);
    }

    private float labelBaseline(Control control, String text, float size) {
        paint.setTextSize(size);
        paint.getTextBounds(text, 0, text.length(), textBounds);
        return control.radius * .47f - textBounds.exactCenterY();
    }

    private float textPixels(float sp) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, sp, getResources().getDisplayMetrics());
    }

    private float fitText(String text, float preferred, float maxWidth, float maxHeight) {
        paint.setTypeface(labelTypeface);
        paint.setTextSize(preferred);
        paint.getTextBounds(text, 0, text.length(), textBounds);
        float width = Math.max(paint.measureText(text), textBounds.width());
        float widthFit = width > maxWidth ? maxWidth / width : 1;
        float heightFit = textBounds.height() > maxHeight ? maxHeight / textBounds.height() : 1;
        return preferred * Math.min(widthFit, heightFit);
    }

    private void updateEditorTextSizes() {
        float maxWidth = (safeRight - safeLeft) * .92f;
        float maxHeight = shortSide * .065f;
        editorDragSize = fitText(editorDrag, Math.max(shortSide * .034f, textPixels(16)), maxWidth, maxHeight);
        editorFinishSize = fitText(editorFinish, Math.max(shortSide * .029f, textPixels(14)), maxWidth, maxHeight);
    }

    public void setListener(Listener listener) {
        if (this.listener == listener) {
            return;
        }
        releaseAll();
        this.listener = listener;
        if (listener != null) {
            listener.onInput(0, 0, 0, 0, 0);
        }
    }

    public void setEditing(boolean editing) {
        if (this.editing != editing) {
            releaseAll();
            this.editing = editing;
            selected = null;
            setContentDescription(editing ? editorFinish : menuDescription);
            notifySelection();
            layoutControls();
        }
    }

    /** Off when the screen around the editor already offers a way to finish. */
    void setEditorFinishHint(boolean visible) {
        editorFinishHint = visible;
        redraw();
    }

    void setEditorListener(EditorListener listener) {
        editorListener = listener;
    }

    /** A preview draws the saved layout and ignores touches (launcher settings). */
    void setPreview(boolean preview) {
        this.preview = preview;
        setClickable(!preview);
        setImportantForAccessibility(preview ? IMPORTANT_FOR_ACCESSIBILITY_NO : IMPORTANT_FOR_ACCESSIBILITY_AUTO);
        redraw();
    }

    boolean hasSelection() {
        return selected != null;
    }

    String selectedName() {
        if (selected == null) return "";
        if (selected == movement) return getContext().getString(R.string.hud_movement);
        if (selected == dpad) return getContext().getString(R.string.hud_dpad);
        return selected.localizedLabel;
    }

    float selectedSize() {
        return selected == null ? 1 : selected.size;
    }

    void setSelectedSize(float size) {
        if (selected == null) return;
        resize(selected, size);
        saveControl(selected);
    }

    private void resize(Control control, float size) {
        control.size = clamp(size, MIN_SIZE, MAX_SIZE, 1);
        float x = control.x;
        float y = control.y;
        control.radius = shortSide * control.baseRadius * controlScale * control.size;
        if (control.label != 0) updateLabelSize(control);
        positionControl(control, x, y);
        if (control == movement) input.configureGeometry(movement.x, movement.y, .67f * movement.radius, shortSide);
        notifySelection();
        redraw();
    }

    private void notifySelection() {
        if (editorListener != null) editorListener.onEditorSelectionChanged();
    }

    public boolean isEditing() {
        return editing;
    }

    boolean areGameplayControlsEnabled() {
        return gameplayControlsEnabled;
    }

    void setGameplayControlsEnabled(boolean enabled) {
        if (gameplayControlsEnabled == enabled) return;
        boolean wasVisible = gameplayControlsVisible();
        gameplayControlsEnabled = enabled;
        preferences.edit().putBoolean("gameplay-controls-enabled", enabled).apply();
        updateGameplayControlsVisibility(wasVisible);
    }

    boolean hidesWithController() {
        return hideWithController;
    }

    void setHideWithController(boolean enabled) {
        if (hideWithController == enabled) return;
        boolean wasVisible = gameplayControlsVisible();
        hideWithController = enabled;
        preferences.edit().putBoolean("hide-with-controller", enabled).apply();
        updateGameplayControlsVisibility(wasVisible);
    }

    boolean showsMenuButton() {
        return showMenuButton;
    }

    // A hidden Menu keeps its touch area and accessibility action, so tapping
    // the same spot (or a controller's Home/Guide button) still opens it.
    void setShowMenuButton(boolean enabled) {
        if (showMenuButton == enabled) return;
        showMenuButton = enabled;
        preferences.edit().putBoolean("show-menu-button", enabled).apply();
        redraw();
    }

    void setPhysicalControllerConnected(boolean connected) {
        if (physicalControllerConnected == connected) return;
        boolean wasVisible = gameplayControlsVisible();
        physicalControllerConnected = connected;
        updateGameplayControlsVisibility(wasVisible);
    }

    /**
     * Menu mode (the game's title menu) keeps only the D-pad, confirm (Agro,
     * the cross button), back (Action, the circle button) and Menu, so the
     * other buttons do not cover the menu.
     */
    void setMenuMode(boolean enabled) {
        if (menuMode == enabled) return;
        menuMode = enabled;
        if (!editing) releaseAll();
        layoutControls();
    }

    boolean isMenuMode() {
        return menuMode;
    }

    private boolean shownInMenuMode(Control control) {
        return control == dpad || control.button == TouchInputState.CROSS || control.button == TouchInputState.CIRCLE;
    }

    /** Confirm and back show what they do on menus instead of their gameplay action. */
    private boolean menuLabels(Control control) {
        return menuMode && !editing && control.menuLabel != null;
    }

    private boolean visibleNow(Control control) {
        return editing || !menuMode || shownInMenuMode(control);
    }

    private boolean gameplayControlsVisible() {
        return gameplayControlsEnabled && !(hideWithController && physicalControllerConnected);
    }

    private void updateGameplayControlsVisibility(boolean wasVisible) {
        if (wasVisible == gameplayControlsVisible()) return;
        if (!editing) releaseAll();
        redraw();
    }

    public float getControlScale() {
        return controlScale;
    }

    public void setControlScale(float scale) {
        controlScale = clamp(scale, .7f, 1.3f, DEFAULT_SCALE);
        preferences.edit().putFloat("scale", controlScale).apply();
        releaseAll();
        layoutControls();
    }

    public float getOpacity() {
        return opacity;
    }

    public void setOpacity(float opacity) {
        this.opacity = clamp(opacity, .2f, 1, DEFAULT_OPACITY);
        preferences.edit().putFloat("opacity", this.opacity).apply();
        redraw();
    }

    public float getCameraSensitivity() {
        return cameraSensitivity;
    }

    public void setCameraSensitivity(float sensitivity) {
        cameraSensitivity = clamp(sensitivity, .35f, 2.5f, DEFAULT_CAMERA_SENSITIVITY);
        preferences.edit().putFloat("sensitivity", cameraSensitivity).apply();
        applyCameraSettings();
    }

    public boolean isCameraXInverted() {
        return invertCameraX;
    }

    public boolean isCameraYInverted() {
        return invertCameraY;
    }

    public void setInvertCamera(boolean invertX, boolean invertY) {
        invertCameraX = invertX;
        invertCameraY = invertY;
        preferences.edit().putBoolean("invert-camera-x", invertX)
                .putBoolean("invert-camera-y", invertY).apply();
        applyCameraSettings();
    }

    public void resetLayout() {
        releaseAll();
        clearSavedLayout(preferences.edit());
    }

    public void resetSettings() {
        releaseAll();
        controlScale = DEFAULT_SCALE;
        opacity = DEFAULT_OPACITY;
        cameraSensitivity = DEFAULT_CAMERA_SENSITIVITY;
        invertCameraX = false;
        invertCameraY = false;
        gameplayControlsEnabled = true;
        hideWithController = true;
        showMenuButton = true;
        applyCameraSettings();
        clearSavedLayout(preferences.edit().clear());
    }

    private void clearSavedLayout(SharedPreferences.Editor changes) {
        for (Control control : controls) clearControlPosition(control, changes);
        clearControlPosition(menu, changes);
        changes.apply();
        layoutControls();
        notifySelection();
    }

    private static void clearControlPosition(Control control, SharedPreferences.Editor changes) {
        control.savedX = Float.NaN;
        control.savedY = Float.NaN;
        control.size = 1;
        changes.remove(control.key + "-x").remove(control.key + "-y").remove(control.key + "-size");
    }

    public void releaseAll() {
        input.reset();
        touchSequence = false;
        setMenuPointer(-1);
        endDrag();
        dispatchInput();
    }

    private void applyCameraSettings() {
        input.configureCamera(cameraSensitivity, invertCameraX, invertCameraY);
        dispatchInput();
    }

    @Override
    protected void onDetachedFromWindow() {
        releaseAll();
        if (staticLayer != null && Build.VERSION.SDK_INT >= 29) {
            staticLayer.discardDisplayList();
            staticLayer = null;
        }
        super.onDetachedFromWindow();
    }

    @Override
    public void onWindowFocusChanged(boolean hasWindowFocus) {
        super.onWindowFocusChanged(hasWindowFocus);
        if (!hasWindowFocus) {
            releaseAll();
        }
    }

    void setSafeBounds(Rect bounds) {
        if (hasSafeBounds && bounds.equals(safeBounds)) return;
        releaseAll();
        hasSafeBounds = true;
        safeBounds.set(bounds);
        layoutControls();
    }

    @Override
    protected void onConfigurationChanged(Configuration configuration) {
        super.onConfigurationChanged(configuration);
        for (Control control : controls) {
            if (control.label != 0) updateLabelSize(control);
        }
        updateLabelSize(menu);
        updateEditorTextSizes();
        redraw();
    }

    @Override
    protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        super.onSizeChanged(width, height, oldWidth, oldHeight);
        releaseAll();
        layoutControls();
    }

    private void layoutControls() {
        safeLeft = hasSafeBounds ? Math.max(0, Math.min(safeBounds.left, getWidth())) : 0;
        safeTop = hasSafeBounds ? Math.max(0, Math.min(safeBounds.top, getHeight())) : 0;
        safeRight = hasSafeBounds ? Math.max(safeLeft, Math.min(safeBounds.right, getWidth())) : getWidth();
        safeBottom = hasSafeBounds ? Math.max(safeTop, Math.min(safeBounds.bottom, getHeight())) : getHeight();
        shortSide = Math.min(safeRight - safeLeft, safeBottom - safeTop);
        for (Control control : controls) {
            layoutControl(control, controlScale);
        }
        layoutControl(menu, controlScale);
        if (menuMode && !editing) {
            // Menus are driven by the arrows: put them where the thumb rests
            // on the stick, which menu mode hides.
            dpad.radius = movement.radius * .9f;
            positionControl(dpad, movement.x, movement.y);
        }
        input.configureGeometry(movement.x, movement.y, .67f * movement.radius, shortSide);
        updateEditorTextSizes();
        redraw();
    }

    private void layoutControl(Control control, float scale) {
        float x = Float.isNaN(control.savedX) ? defaultX(control)
                : safeLeft + control.savedX * (safeRight - safeLeft);
        float normalizedY = Float.isNaN(control.savedY) ? control.anchorY : control.savedY;
        float y = safeTop + normalizedY * (safeBottom - safeTop);
        control.radius = shortSide * control.baseRadius * scale * control.size;
        if (control.label != 0) updateLabelSize(control);
        positionControl(control, x, y);
    }

    private float defaultX(Control control) {
        if (control == menu || control.button == TouchInputState.MAP) {
            return (safeLeft + safeRight) / 2 + shortSide * control.anchorX;
        }
        float edge = control.anchorX < 0 ? safeRight : safeLeft;
        return edge + shortSide * control.anchorX;
    }

    private boolean positionControl(Control control, float x, float y) {
        float margin = control.radius + shortSide * .012f;
        float clampedX = clamp(x, safeLeft + margin, safeRight - margin, (safeLeft + safeRight) / 2);
        float clampedY = clamp(y, safeTop + margin, safeBottom - margin, (safeTop + safeBottom) / 2);
        boolean moved = control.x != clampedX || control.y != clampedY;
        control.x = clampedX;
        control.y = clampedY;
        return moved;
    }

    private void setMenuPointer(int pointer) {
        boolean changed = (menuPointer == -1) != (pointer == -1);
        menuPointer = pointer;
        if (changed && !editing) {
            redraw();
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (preview) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            releaseAll();
            touchSequence = true;
        } else if (action == MotionEvent.ACTION_CANCEL) {
            releaseAll();
            return true;
        }
        if (!touchSequence || shortSide == 0) {
            return true;
        }
        int index = event.getActionIndex();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                onPointerDown(event, index);
                break;
            case MotionEvent.ACTION_MOVE:
                onPointerMove(event);
                break;
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_UP:
                onPointerUp(event, index);
                if (action == MotionEvent.ACTION_UP) {
                    releaseAll();
                }
                break;
            default:
                break;
        }
        dispatchInput();
        return true;
    }

    private void onPointerDown(MotionEvent event, int index) {
        int id = event.getPointerId(index);
        float x = event.getX(index);
        float y = event.getY(index);
        if (hit(menu, x, y)) {
            if (menuPointer == -1) {
                setMenuPointer(id);
                menuDownX = x;
                menuDownY = y;
            }
            return;
        }
        if (!editing && !gameplayControlsVisible()) return;
        Control control = controlAt(x, y);
        if (editing) {
            if (dragPointer == -1 && control != null) {
                dragPointer = id;
                dragControl = control;
                dragOffsetX = control.x - x;
                dragOffsetY = control.y - y;
                if (selected != control) {
                    selected = control;
                    notifySelection();
                }
                redraw();
            } else if (dragControl != null && pinchPointer == -1) {
                // A second finger turns the drag into a pinch that resizes the held control.
                int dragIndex = event.findPointerIndex(dragPointer);
                if (dragIndex >= 0) {
                    pinchPointer = id;
                    pinchStartDistance = Math.max(1, (float) Math.hypot(x - event.getX(dragIndex),
                            y - event.getY(dragIndex)));
                    pinchStartSize = dragControl.size;
                }
            }
        } else {
            input.pointerDown(id, x, y, event.getEventTime(), buttonOf(control, x, y),
                    control == movement, isCameraArea(x, y, control));
        }
    }

    private void onPointerMove(MotionEvent event) {
        if (editing) {
            if (dragPointer == -1 && menuPointer != -1) {
                int index = event.findPointerIndex(menuPointer);
                if (index >= 0 && Math.hypot(event.getX(index) - menuDownX, event.getY(index) - menuDownY)
                        > shortSide * .012f) {
                    dragPointer = menuPointer;
                    setMenuPointer(-1);
                    dragControl = menu;
                    dragOffsetX = menu.x - menuDownX;
                    dragOffsetY = menu.y - menuDownY;
                }
            }
            if (dragControl != null) {
                int index = event.findPointerIndex(dragPointer);
                int pinchIndex = pinchPointer == -1 ? -1 : event.findPointerIndex(pinchPointer);
                if (index >= 0 && pinchIndex >= 0) {
                    float distance = (float) Math.hypot(event.getX(pinchIndex) - event.getX(index),
                            event.getY(pinchIndex) - event.getY(index));
                    resize(dragControl, pinchStartSize * distance / pinchStartDistance);
                } else if (index >= 0 && positionControl(dragControl, event.getX(index) + dragOffsetX,
                        event.getY(index) + dragOffsetY)) {
                    redraw();
                }
            }
            return;
        }
        if (!gameplayControlsVisible()) return;
        int cameraIndex = event.findPointerIndex(input.cameraPointerId());
        if (cameraIndex >= 0) {
            for (int sample = 0; sample < event.getHistorySize(); sample++) {
                input.cameraHistory(event.getHistoricalX(cameraIndex, sample),
                        event.getHistoricalY(cameraIndex, sample), event.getHistoricalEventTime(sample));
            }
        }
        for (int index = 0; index < event.getPointerCount(); index++) {
            int id = event.getPointerId(index);
            if (id == menuPointer) {
                continue;
            }
            float x = event.getX(index);
            float y = event.getY(index);
            int button = index == cameraIndex ? 0 : buttonOf(controlAt(x, y), x, y);
            input.pointerMove(id, x, y, event.getEventTime(), button);
        }
    }

    private void onPointerUp(MotionEvent event, int index) {
        int id = event.getPointerId(index);
        if (id == menuPointer) {
            setMenuPointer(-1);
            if (hit(menu, event.getX(index), event.getY(index))) {
                performClick();
            }
        } else if (id == pinchPointer) {
            pinchPointer = -1;
            if (dragControl != null) {
                int dragIndex = event.findPointerIndex(dragPointer);
                if (dragIndex >= 0) {
                    dragOffsetX = dragControl.x - event.getX(dragIndex);
                    dragOffsetY = dragControl.y - event.getY(dragIndex);
                }
            }
        } else if (id == dragPointer) {
            if (pinchPointer == -1) {
                positionControl(dragControl, event.getX(index) + dragOffsetX, event.getY(index) + dragOffsetY);
            }
            endDrag();
        } else if (editing) {
            return;
        } else {
            input.pointerUp(id);
        }
    }

    @Override
    public boolean performClick() {
        super.performClick();
        releaseAll();
        if (listener != null) {
            listener.onMenu();
        }
        return true;
    }

    private void endDrag() {
        pinchPointer = -1;
        if (dragControl == null) {
            return;
        }
        saveControl(dragControl);
        dragPointer = -1;
        dragControl = null;
        input.configureGeometry(movement.x, movement.y, .67f * movement.radius, shortSide);
        redraw();
    }

    private void saveControl(Control control) {
        float width = safeRight - safeLeft;
        float height = safeBottom - safeTop;
        if (width > 0 && height > 0) {
            control.savedX = (control.x - safeLeft) / width;
            control.savedY = (control.y - safeTop) / height;
            preferences.edit().putFloat(control.key + "-x", control.savedX)
                    .putFloat(control.key + "-y", control.savedY)
                    .putFloat(control.key + "-size", control.size).apply();
        }
    }

    private Control controlAt(float x, float y) {
        Control closest = null;
        float bestDistance = Float.POSITIVE_INFINITY;
        for (Control control : controls) {
            if (control != dpad && visibleNow(control) && hit(control, x, y)) {
                float distance = normalizedDistanceSquared(control, x, y);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    closest = control;
                }
            }
        }
        return closest == null && hit(dpad, x, y) ? dpad : closest;
    }

    private boolean isCameraArea(float x, float y, Control control) {
        return control == null && x >= safeLeft + .46f * (safeRight - safeLeft) && x <= safeRight
                && y >= safeTop && y <= safeBottom && !hit(menu, x, y);
    }

    private boolean hit(Control control, float x, float y) {
        float radius = control.radius + shortSide * .009f;
        float dx = x - control.x;
        float dy = y - control.y;
        return dx * dx + dy * dy <= radius * radius;
    }

    private static float normalizedDistanceSquared(Control control, float x, float y) {
        float dx = (x - control.x) / control.radius;
        float dy = (y - control.y) / control.radius;
        return dx * dx + dy * dy;
    }

    private int buttonOf(Control control, float x, float y) {
        if (control != dpad) {
            return control == null ? 0 : control.button;
        }
        return TouchInputState.dpadDirection((x - dpad.x) / dpad.radius, (y - dpad.y) / dpad.radius);
    }

    // A zero button identifies the left analog control.
    RectF controlBounds(int button) {
        for (Control control : controls) {
            if (control.button == button) {
                return boundsOf(control);
            }
        }
        throw new IllegalArgumentException("Unknown touch control: " + button);
    }

    RectF menuBounds() {
        return boundsOf(menu);
    }

    RectF dpadBounds() {
        return boundsOf(dpad);
    }

    private static RectF boundsOf(Control control) {
        return new RectF(control.x - control.radius, control.y - control.radius,
                control.x + control.radius, control.y + control.radius);
    }

    private void onCameraIdle() {
        cameraIdlePosted = false;
        dispatchInput();
    }

    private void dispatchInput() {
        input.expireCamera(SystemClock.uptimeMillis());
        boolean buttonsChanged = input.buttons != drawnButtons;
        boolean redraw = buttonsChanged || input.moveX != drawnMoveX || input.moveY != drawnMoveY;
        if (redraw || input.cameraX != sentCameraX || input.cameraY != sentCameraY) {
            drawnButtons = input.buttons;
            drawnMoveX = input.moveX;
            drawnMoveY = input.moveY;
            sentCameraX = input.cameraX;
            sentCameraY = input.cameraY;
            if (listener != null) {
                listener.onInput(drawnButtons, drawnMoveX, drawnMoveY, sentCameraX, sentCameraY);
            }
            if (buttonsChanged) {
                redraw();
            } else if (redraw) {
                // Only the stick knob moved: keep the cached static layer.
                postInvalidateOnAnimation();
            }
        }
        if (input.cameraIdleAt == 0) {
            if (cameraIdlePosted) {
                removeCallbacks(cameraIdle);
                cameraIdlePosted = false;
            }
        } else if (!cameraIdlePosted) {
            long delay = Math.max(1, input.cameraIdleAt - SystemClock.uptimeMillis());
            cameraIdlePosted = postDelayed(cameraIdle, delay);
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (shortSide == 0) {
            return;
        }
        // Everything except the stick knob changes only on press, drag or a
        // settings change. On the GPU path it lives in a cached compositing
        // layer, so moving the stick replays one texture plus the knob instead
        // of every outline, glyph and label.
        if (Build.VERSION.SDK_INT >= 29 && canvas.isHardwareAccelerated()) {
            if (staticLayer == null) {
                staticLayer = new RenderNode("touch-controls");
                staticLayer.setUseCompositingLayer(true, null);
                staticDirty = true;
            }
            if (staticDirty || staticLayer.getWidth() != getWidth() || staticLayer.getHeight() != getHeight()) {
                staticLayer.setPosition(0, 0, getWidth(), getHeight());
                RecordingCanvas layer = staticLayer.beginRecording(getWidth(), getHeight());
                try {
                    drawStatic(layer);
                } finally {
                    staticLayer.endRecording();
                }
                staticDirty = false;
            }
            canvas.drawRenderNode(staticLayer);
        } else {
            drawStatic(canvas);
        }
        if ((editing || gameplayControlsVisible()) && visibleNow(movement)) drawKnob(canvas);
    }

    /** Marks the cached static controls stale and schedules a frame. */
    private void redraw() {
        staticDirty = true;
        postInvalidateOnAnimation();
    }

    private void drawStatic(Canvas canvas) {
        canvas.save();
        canvas.clipRect(safeLeft, safeTop, safeRight, safeBottom);
        if (editing) {
            drawEditor(canvas);
        }
        if (editing || gameplayControlsVisible()) {
            drawDpad(canvas);
            for (Control control : controls) {
                if (!visibleNow(control)) {
                    continue;
                } else if (control == movement) {
                    drawMovement(canvas);
                } else if (control != dpad) {
                    drawButton(canvas, control, (drawnButtons & control.button) != 0);
                }
            }
        }
        if (editing || showMenuButton) drawButton(canvas, menu, menuPointer != -1 || editing);
        canvas.restore();
    }

    private void drawEditor(Canvas canvas) {
        fill(0x8c0d0d0f, 1);
        canvas.drawRect(safeLeft, safeTop, safeRight, safeBottom, paint);
        paint.setTypeface(labelTypeface);
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(editorDragSize);
        fill(GLYPH, .95f);
        float x = (safeLeft + safeRight) / 2;
        float y = safeTop + (safeBottom - safeTop) * .30f;
        canvas.drawText(editorDrag, x, y, paint);
        if (!editorFinishHint) return;
        paint.setTextSize(editorFinishSize);
        fill(GLYPH, .8f);
        canvas.drawText(editorFinish, x, y + Math.max(shortSide * .045f, editorFinishSize * 1.25f), paint);
    }

    private float visibility() {
        return editing ? Math.max(opacity, .85f) : opacity;
    }

    private void drawMovement(Canvas canvas) {
        canvas.save();
        canvas.translate(movement.x, movement.y);
        canvas.scale(movement.radius, movement.radius);
        float visibility = visibility();
        drawRim(canvas, visibility, false, movement);
        stroke(INNER, visibility, .016f);
        canvas.drawCircle(0, 0, .64f, paint);
        stroke(OUTLINE, visibility * .8f, .03f);
        for (int quarter = 0; quarter < 4; quarter++) {
            path.rewind();
            path.moveTo(-.055f, -.80f);
            path.lineTo(0, -.86f);
            path.lineTo(.055f, -.80f);
            canvas.drawPath(path, paint);
            canvas.rotate(90);
        }

        canvas.restore();
    }

    private void drawKnob(Canvas canvas) {
        canvas.save();
        canvas.clipRect(safeLeft, safeTop, safeRight, safeBottom);
        canvas.translate(movement.x, movement.y);
        canvas.scale(movement.radius, movement.radius);
        float visibility = visibility();
        boolean moving = drawnMoveX != 0 || drawnMoveY != 0;
        float x = drawnMoveX * .67f;
        float y = drawnMoveY * .67f;
        fill(moving ? PRESSED_FILL : KNOB, visibility);
        canvas.drawCircle(x, y, .34f, paint);
        stroke(OUTLINE, visibility, .035f);
        canvas.drawCircle(x, y, .34f, paint);
        canvas.restore();
    }

    private void drawDpad(Canvas canvas) {
        canvas.save();
        canvas.translate(dpad.x, dpad.y);
        canvas.scale(dpad.radius, dpad.radius);
        float visibility = visibility();
        if (editing) drawEditOutline(canvas, visibility, dpad);
        for (int button = TouchInputState.UP; button <= TouchInputState.LEFT; button <<= 1) {
            boolean pressed = (drawnButtons & button) != 0 || dragControl == dpad;
            // Four separate keys, like a classic touch D-pad.
            fill(pressed ? PRESSED_FILL : WASH, visibility);
            canvas.drawRoundRect(-.25f, -.98f, .25f, -.46f, .09f, .09f, paint);
            stroke(OUTLINE, visibility, .04f);
            canvas.drawRoundRect(-.25f, -.98f, .25f, -.46f, .09f, .09f, paint);
            fill(GLYPH, visibility);
            path.rewind();
            path.moveTo(-.11f, -.64f);
            path.lineTo(0, -.80f);
            path.lineTo(.11f, -.64f);
            path.close();
            canvas.drawPath(path, paint);
            canvas.rotate(90);
        }
        canvas.restore();
    }

    private void drawButton(Canvas canvas, Control control, boolean pressed) {
        canvas.save();
        canvas.translate(control.x, control.y);
        canvas.scale(control.radius, control.radius);
        float visibility = visibility();
        drawRim(canvas, visibility, pressed || dragControl == control, control);
        if (control == menu) {
            canvas.translate(0, -.26f);
            canvas.scale(.66f, .66f);
            stroke(GLYPH, visibility, .052f);
            drawSigil(canvas);
        } else if (menuLabels(control)) {
            canvas.translate(0, -.26f);
            stroke(GLYPH, visibility, .07f);
            path.rewind();
            if (control.button == TouchInputState.CROSS) {
                path.moveTo(-.27f, -.01f);
                path.lineTo(-.08f, .18f);
                path.lineTo(.28f, -.21f);
            } else {
                path.moveTo(.25f, .24f);
                path.lineTo(.25f, -.01f);
                path.quadTo(.25f, -.19f, .07f, -.19f);
                path.lineTo(-.25f, -.19f);
                path.moveTo(-.11f, -.33f);
                path.lineTo(-.25f, -.19f);
                path.lineTo(-.11f, -.05f);
            }
            canvas.drawPath(path, paint);
        } else {
            canvas.translate(0, -.26f);
            canvas.scale(.94f, .94f);
            drawButtonSymbol(canvas, control.button, pressed ? GLYPH_PRESSED : GLYPH, visibility);
        }
        canvas.restore();
        if (control.label != 0) {
            // Text at a fractional (< 1 px) paint size loses glyph advances on
            // Android even when the canvas is enlarged. Rasterize at pixel size.
            paint.setTypeface(labelTypeface);
            paint.setTextAlign(Paint.Align.CENTER);
            fill(GLYPH, visibility);
            paint.setShadowLayer(Math.max(1, control.radius * .05f), 0, control.radius * .02f,
                    LABEL_SHADOW);
            if (control.button == TouchInputState.L1) {
                paint.setTextSize(control.radius * .54f);
                canvas.drawText("L1", control.x, control.y - control.radius * .08f, paint);
            }
            boolean menuText = menuLabels(control);
            paint.setTextSize(menuText ? control.menuLabelSize : control.labelSize);
            canvas.drawText(menuText ? control.menuLabel : control.localizedLabel, control.x,
                    control.y + (menuText ? control.menuLabelBaseline : control.labelBaseline), paint);
            paint.clearShadowLayer();
        }
    }

    private void drawRim(Canvas canvas, float visibility, boolean highlight, Control control) {
        fill(highlight ? PRESSED_FILL : WASH, visibility);
        canvas.drawCircle(0, 0, .97f, paint);
        stroke(OUTLINE, visibility, .045f);
        canvas.drawCircle(0, 0, .955f, paint);
        if (editing) drawEditOutline(canvas, visibility, control);
    }

    private void drawEditOutline(Canvas canvas, float visibility, Control control) {
        if (control != selected) return;
        stroke(SELECTED, 1, .05f);
        canvas.drawCircle(0, 0, 1.06f, paint);
    }

    private void drawButtonSymbol(Canvas canvas, int mask, int color, float visibility) {
        stroke(color, visibility, .058f);
        switch (mask) {
            case TouchInputState.TRIANGLE:
                drawBoot(canvas);
                break;
            case TouchInputState.SQUARE:
                drawSword(canvas, color, visibility, false);
                break;
            case TouchInputState.CIRCLE:
                drawSword(canvas, color, visibility, true);
                break;
            case TouchInputState.CROSS:
                drawHorseHead(canvas, color, visibility);
                break;
            case TouchInputState.R1:
                drawGrippingHand(canvas);
                break;
            case TouchInputState.LEFT:
            case TouchInputState.RIGHT:
                float direction = mask == TouchInputState.LEFT ? -1 : 1;
                path.rewind();
                path.moveTo(-direction * .08f, -.26f);
                path.lineTo(direction * .21f, 0);
                path.lineTo(-direction * .08f, .26f);
                canvas.drawPath(path, paint);
                break;
            case TouchInputState.MAP:
                path.rewind();
                path.moveTo(-.36f, -.18f);
                path.lineTo(-.12f, -.28f);
                path.lineTo(.12f, -.18f);
                path.lineTo(.36f, -.28f);
                path.lineTo(.36f, .15f);
                path.lineTo(.12f, .25f);
                path.lineTo(-.12f, .15f);
                path.lineTo(-.36f, .25f);
                path.close();
                canvas.drawPath(path, paint);
                canvas.drawLine(-.12f, -.28f, -.12f, .15f, paint);
                canvas.drawLine(.12f, -.18f, .12f, .25f, paint);
                break;
            default:
                break;
        }
    }

    private void drawHorseHead(Canvas canvas, int color, float visibility) {
        path.rewind();
        path.moveTo(-.36f, .28f);
        path.cubicTo(-.34f, .07f, -.32f, -.20f, -.18f, -.27f);
        path.lineTo(-.17f, -.43f);
        path.lineTo(-.03f, -.31f);
        path.lineTo(.06f, -.41f);
        path.lineTo(.10f, -.25f);
        path.quadTo(.17f, -.19f, .20f, -.09f);
        path.lineTo(.35f, .08f);
        path.quadTo(.42f, .17f, .30f, .22f);
        path.quadTo(.24f, .25f, .17f, .20f);
        path.lineTo(.02f, .10f);
        path.quadTo(-.04f, .18f, -.01f, .28f);
        path.close();
        path.moveTo(-.15f, -.19f);
        path.quadTo(-.24f, -.08f, -.24f, .15f);
        canvas.drawPath(path, paint);
        fill(color, visibility);
        canvas.drawCircle(.07f, -.12f, .042f, paint);
    }

    private void drawSword(Canvas canvas, int color, float visibility, boolean lit) {
        canvas.save();
        canvas.rotate(43);
        if (lit) {
            fill(GLYPH, visibility);
            paint.setShader(swordGlow);
            canvas.drawCircle(0, SWORD_TIP_Y, SWORD_GLOW_RADIUS, paint);
            paint.setShader(null);
        }
        stroke(color, visibility, .058f);
        path.rewind();
        path.moveTo(0, SWORD_TIP_Y);
        path.lineTo(.096f, -.25f);
        path.lineTo(.080f, .12f);
        path.lineTo(-.080f, .12f);
        path.lineTo(-.096f, -.25f);
        path.close();
        canvas.drawPath(path, paint);
        canvas.drawLine(-.18f, .12f, .18f, .12f, paint);
        canvas.drawLine(0, .12f, 0, .34f, paint);
        canvas.drawLine(-.057f, .34f, .057f, .34f, paint);
        if (lit) {
            fill(GLYPH, visibility);
            path.rewind();
            path.moveTo(0, SWORD_TIP_Y - .24f);
            path.lineTo(.045f, SWORD_TIP_Y - .047f);
            path.lineTo(.17f, SWORD_TIP_Y);
            path.lineTo(.045f, SWORD_TIP_Y + .047f);
            path.lineTo(0, SWORD_TIP_Y + .19f);
            path.lineTo(-.045f, SWORD_TIP_Y + .047f);
            path.lineTo(-.17f, SWORD_TIP_Y);
            path.lineTo(-.045f, SWORD_TIP_Y - .047f);
            path.close();
            canvas.drawPath(path, paint);
        }
        canvas.restore();
    }

    private void drawBoot(Canvas canvas) {
        path.rewind();
        path.moveTo(-.28f, -.34f);
        path.lineTo(.02f, -.34f);
        path.lineTo(.04f, -.09f);
        path.quadTo(.06f, 0, .19f, .028f);
        path.quadTo(.39f, .043f, .39f, .18f);
        path.lineTo(.39f, .26f);
        path.lineTo(-.08f, .26f);
        path.lineTo(-.12f, .22f);
        path.lineTo(-.16f, .26f);
        path.lineTo(-.33f, .26f);
        path.lineTo(-.33f, .12f);
        path.quadTo(-.27f, -.10f, -.28f, -.34f);
        path.close();
        canvas.drawPath(path, paint);
        canvas.drawLine(-.29f, .15f, .38f, .15f, paint);
        canvas.drawLine(-.11f, -.17f, .03f, -.17f, paint);
        canvas.drawLine(-.09f, -.06f, .05f, -.06f, paint);
    }

    private void drawGrippingHand(Canvas canvas) {
        path.rewind();
        path.moveTo(-.14f, .32f);
        path.lineTo(-.15f, .22f);
        path.quadTo(-.31f, .13f, -.34f, -.06f);
        path.quadTo(-.36f, -.17f, -.29f, -.21f);
        path.quadTo(-.24f, -.24f, -.19f, -.19f);
        path.quadTo(-.18f, -.33f, -.08f, -.35f);
        path.quadTo(0, -.36f, .03f, -.31f);
        path.quadTo(.12f, -.37f, .18f, -.28f);
        path.quadTo(.28f, -.31f, .31f, -.21f);
        path.quadTo(.39f, -.22f, .39f, -.10f);
        path.quadTo(.37f, .11f, .24f, .22f);
        path.lineTo(.23f, .32f);
        path.close();
        path.moveTo(-.19f, -.19f);
        path.lineTo(-.08f, -.10f);
        path.quadTo(.05f, -.13f, .08f, -.06f);
        path.quadTo(.11f, .025f, -.05f, .05f);
        path.moveTo(.03f, -.31f);
        path.lineTo(.06f, -.18f);
        path.moveTo(.18f, -.28f);
        path.lineTo(.20f, -.13f);
        path.moveTo(.31f, -.21f);
        path.lineTo(.32f, -.10f);
        canvas.drawPath(path, paint);
    }

    private void drawSigil(Canvas canvas) {
        path.rewind();
        path.moveTo(0, -.58f);
        path.lineTo(.52f, 0);
        path.lineTo(0, .58f);
        path.lineTo(-.52f, 0);
        path.close();
        path.moveTo(-.30f, .03f);
        path.lineTo(-.09f, -.19f);
        path.lineTo(.10f, .11f);
        path.lineTo(.29f, -.08f);
        canvas.drawPath(path, paint);
    }

    private void fill(int color, float opacity) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(color);
        paint.setAlpha(Math.round((color >>> 24) * opacity));
    }

    private void stroke(int color, float opacity, float lineWidth) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setColor(color);
        paint.setAlpha(Math.round((color >>> 24) * opacity));
        paint.setStrokeWidth(lineWidth);
        paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeJoin(Paint.Join.ROUND);
    }

    private static float clamp(float value, float min, float max, float fallback) {
        return Float.isFinite(value) && min <= max ? Math.max(min, Math.min(max, value)) : fallback;
    }

    private static final class Control {
        final String key;
        final int label;
        String localizedLabel;
        final int button;
        final float anchorX;
        final float anchorY;
        final float baseRadius;
        float savedX = Float.NaN;
        float savedY = Float.NaN;
        float x;
        float y;
        float radius;
        float size = 1;
        float labelSize;
        String menuLabel;
        float menuLabelSize;
        float menuLabelBaseline;
        float labelBaseline;

        Control(String key, int label, int button, float anchorX, float anchorY, float baseRadius) {
            this.key = key;
            this.label = label;
            this.button = button;
            this.anchorX = anchorX;
            this.anchorY = anchorY;
            this.baseRadius = baseRadius;
        }
    }
}
