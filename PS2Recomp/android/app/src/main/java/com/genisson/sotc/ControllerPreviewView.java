package com.genisson.sotc;

import static com.genisson.sotc.AndroidController.Control.*;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.View;
import java.util.Locale;

final class ControllerPreviewView extends View {
    private static final int WIDTH = 448;
    private static final int HEIGHT = 218;
    private static final int SHELL = 0xff3c3227;
    private static final int WELL = 0xff221d18;
    private static final int BORDER = 0xff8f7755;
    private static final int ACTIVE = LauncherScreen.GOLD;
    private static final int TARGET = LauncherScreen.CREAM;
    private static final AndroidController.Control[] FACE = {CROSS, CIRCLE, SQUARE, TRIANGLE};
    private static final AndroidController.Control[] DPAD = {UP, RIGHT, DOWN, LEFT};
    private static final int[] FACE_X = {0, 28, -28, 0};
    private static final int[] FACE_Y = {28, 0, 0, -28};
    private static final int[] DPAD_X = {0, 18, 0, -18};
    private static final int[] DPAD_Y = {-18, 0, 18, 0};

    private enum Family {
        STANDARD(new String[] {"A", "B", "X", "Y"}, "LB", "RB", "LT", "RT", "View", "Menu"),
        PLAYSTATION(new String[] {"×", "○", "□", "△"}, "L1", "R1", "L2", "R2", "Share", "Options"),
        NINTENDO(new String[] {"B", "A", "Y", "X"}, "L", "R", "ZL", "ZR", "−", "+");

        final String[] face;
        final String leftShoulder;
        final String rightShoulder;
        final String leftTrigger;
        final String rightTrigger;
        final String select;
        final String start;

        Family(String[] face, String leftShoulder, String rightShoulder, String leftTrigger,
               String rightTrigger, String select, String start) {
            this.face = face;
            this.leftShoulder = leftShoulder;
            this.rightShoulder = rightShoulder;
            this.leftTrigger = leftTrigger;
            this.rightTrigger = rightTrigger;
            this.select = select;
            this.start = start;
        }

        static Family from(AndroidController.Device device) {
            if (device == null) return STANDARD;
            String name = device.name.toLowerCase(Locale.ROOT);
            if (device.vendorId == 0x054c || name.contains("playstation")
                    || name.contains("dualsense") || name.contains("dualshock")) return PLAYSTATION;
            if (device.vendorId == 0x057e || name.contains("nintendo")
                    || name.contains("joy-con")) return NINTENDO;
            return STANDARD;
        }
    }

    private record Frame(Family family, int buttons, float lx, float ly, float rx, float ry,
                         float leftTrigger, float rightTrigger, AndroidController.Control target) {}

    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF rect = new RectF();
    private final Path shell = new Path();
    private Frame frame = new Frame(Family.STANDARD, 0, 0, 0, 0, 0, 0, 0, null);

    ControllerPreviewView(Context context) {
        super(context);
        paint.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        paint.setTextAlign(Paint.Align.CENTER);
        shell.moveTo(-139, -74);
        shell.cubicTo(-185, -75, -197, -62, -207, -32);
        shell.cubicTo(-222, 13, -228, 83, -198, 93);
        shell.cubicTo(-172, 101, -147, 63, -125, 58);
        shell.cubicTo(-78, 48, 78, 48, 125, 58);
        shell.cubicTo(147, 63, 172, 101, 198, 93);
        shell.cubicTo(228, 83, 222, 13, 207, -32);
        shell.cubicTo(197, -62, 185, -75, 139, -74);
        shell.cubicTo(89, -70, -89, -70, -139, -74);
        shell.close();
    }

    void update(AndroidController.Device device, AndroidController.Snapshot state,
                AndroidController.Control target) {
        Family family = Family.from(device);
        Frame next = state == null ? new Frame(family, 0, 0, 0, 0, 0, 0, 0, target)
                : new Frame(family, state.buttons, state.lx, state.ly, state.rx, state.ry,
                        state.leftTrigger, state.rightTrigger, target);
        if (!frame.equals(next)) {
            frame = next;
            invalidate();
        }
    }

    String inputName(AndroidController.Control input, String fallback, String[] playStationNames) {
        Family family = frame.family;
        return switch (input) {
            case CROSS, CIRCLE, SQUARE, TRIANGLE -> (family == Family.PLAYSTATION
                    ? playStationNames : family.face)[input.ordinal()];
            case SELECT -> family.select;
            case START -> family.start;
            case L1 -> family.leftShoulder;
            case R1 -> family.rightShoulder;
            case L2 -> family.leftTrigger;
            case R2 -> family.rightTrigger;
            default -> fallback;
        };
    }

    @Override protected void onMeasure(int widthSpec, int heightSpec) {
        int width = MeasureSpec.getSize(widthSpec);
        int height = Math.min(LauncherScreen.dp(getContext(), 240), Math.round(width * HEIGHT / (float) WIDTH));
        setMeasuredDimension(width, resolveSize(height, heightSpec));
    }

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        float scale = Math.min(getWidth() / (float) WIDTH, getHeight() / (float) HEIGHT);
        canvas.save();
        canvas.translate(getWidth() / 2f, getHeight() / 2f + 8 * scale);
        canvas.scale(scale, scale);
        drawTrigger(canvas, -132, frame.leftTrigger, frame.family.leftTrigger, L2);
        drawTrigger(canvas, 132, frame.rightTrigger, frame.family.rightTrigger, R2);

        paint.setColor(SHELL);
        canvas.drawPath(shell, paint);
        outline(BORDER, 2);
        canvas.drawPath(shell, paint);
        paint.setStyle(Paint.Style.FILL);

        boolean symmetrical = frame.family == Family.PLAYSTATION;
        capsule(canvas, -132, -65, 78, 22, frame.family.leftShoulder, L1);
        capsule(canvas, 132, -65, 78, 22, frame.family.rightShoulder, R1);
        capsule(canvas, -43, -37, 66, 22, frame.family.select, SELECT);
        capsule(canvas, 43, -37, 66, 22, frame.family.start, START);
        for (int i = 0; i < FACE.length; i++) {
            int x = 141 + FACE_X[i];
            int y = -18 + FACE_Y[i];
            circle(canvas, x, y, 13, pressed(FACE[i]) ? ACTIVE : WELL, frame.target == FACE[i]);
            label(canvas, frame.family.face[i], x, y, 17, pressed(FACE[i]) ? WELL : TARGET);
        }
        drawDpad(canvas, symmetrical ? -141 : -61, symmetrical ? -18 : 32);
        drawStick(canvas, symmetrical ? -63 : -141, symmetrical ? 37 : -18, frame.lx, frame.ly,
                L3, LEFT_X, LEFT_Y);
        drawStick(canvas, 63, 37, frame.rx, frame.ry, R3, RIGHT_X, RIGHT_Y);
        canvas.restore();
    }

    private void drawDpad(Canvas canvas, int x, int y) {
        roundRect(canvas, x - 27, y - 27, 54, 54, 8, WELL);
        for (int i = 0; i < DPAD.length; i++) {
            int dx = x + DPAD_X[i];
            int dy = y + DPAD_Y[i];
            boolean active = pressed(DPAD[i]);
            boolean target = frame.target == DPAD[i];
            roundRect(canvas, dx - 8, dy - 8, 16, 16, 4, active ? ACTIVE : SHELL);
            if (target) roundOutline(canvas, 4, TARGET);
            paint.setColor(active ? WELL : LauncherScreen.MUTED);
            canvas.drawCircle(dx, dy, 2.4f, paint);
        }
    }

    private void drawStick(Canvas canvas, int x, int y, float dx, float dy, AndroidController.Control press,
                           AndroidController.Control horizontal, AndroidController.Control vertical) {
        boolean target = frame.target == horizontal || frame.target == vertical || frame.target == press;
        circle(canvas, x, y, 27, WELL, target);
        float tipX = x + dx * 12;
        float tipY = y + dy * 12;
        boolean moved = Math.abs(dx) > .05f || Math.abs(dy) > .05f;
        if (moved) {
            paint.setColor(ACTIVE);
            paint.setStrokeWidth(3);
            canvas.drawLine(x, y, tipX, tipY, paint);
        }
        circle(canvas, tipX, tipY, 13, pressed(press) || moved ? ACTIVE : SHELL, frame.target == press);
    }

    private void drawTrigger(Canvas canvas, int x, float amount, String title, AndroidController.Control control) {
        amount = pressed(control) && amount == 0 ? 1 : amount;
        roundRect(canvas, x - 39, -105, 78, 25, 7, WELL);
        if (amount > 0) {
            canvas.save();
            canvas.clipRect(x - 39, -105, x - 39 + amount * 78, -80);
            paint.setColor(ACTIVE);
            canvas.drawRoundRect(rect, 7, 7, paint);
            canvas.restore();
        }
        roundOutline(canvas, 7, frame.target == control ? TARGET : BORDER);
        label(canvas, title, x, -92.5f, 14, amount > .58f ? WELL : TARGET);
    }

    private void capsule(Canvas canvas, int x, int y, int width, int height,
                         String title, AndroidController.Control control) {
        boolean active = pressed(control);
        roundRect(canvas, x - width / 2f, y - height / 2f, width, height, height / 2f, active ? ACTIVE : WELL);
        roundOutline(canvas, height / 2f, frame.target == control ? TARGET : BORDER);
        label(canvas, title, x, y, 14, active ? WELL : TARGET);
    }

    private void circle(Canvas canvas, float x, float y, float radius, int fill, boolean target) {
        paint.setColor(fill);
        canvas.drawCircle(x, y, radius, paint);
        outline(target ? TARGET : BORDER, target ? 3 : 1.5f);
        canvas.drawCircle(x, y, radius, paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private void roundRect(Canvas canvas, float x, float y, int width, int height, float radius, int fill) {
        rect.set(x, y, x + width, y + height);
        paint.setColor(fill);
        canvas.drawRoundRect(rect, radius, radius, paint);
    }

    private void roundOutline(Canvas canvas, float radius, int color) {
        outline(color, color == TARGET ? 3 : 1.5f);
        canvas.drawRoundRect(rect, radius, radius, paint);
        paint.setStyle(Paint.Style.FILL);
    }

    private void outline(int color, float width) {
        paint.setStyle(Paint.Style.STROKE);
        paint.setColor(color);
        paint.setStrokeWidth(width);
    }

    private void label(Canvas canvas, String text, float x, float y, int size, int color) {
        paint.setTextSize(size);
        paint.setColor(color);
        canvas.drawText(text, x, y - (paint.ascent() + paint.descent()) / 2f, paint);
    }

    private boolean pressed(AndroidController.Control control) {
        return (frame.buttons & control.mask) != 0;
    }
}
