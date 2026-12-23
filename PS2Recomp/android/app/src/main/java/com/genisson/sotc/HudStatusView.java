package com.genisson.sotc;

import android.content.Context;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/** The frame counter and save state messages over the game, in the phone's own font and text size. */
final class HudStatusView extends FrameLayout {
    private final LinearLayout topLeft;
    private final TextView counter;
    private final TextView message;
    private String displayed = "";

    HudStatusView(Context context) {
        super(context);
        // One line along the top edge, above the D-pad.
        topLeft = new LinearLayout(context);
        topLeft.setGravity(Gravity.CENTER_VERTICAL);
        addView(topLeft, new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.LEFT));
        counter = pill(context, 14);
        counter.setFontFeatureSettings("tnum"); // Equal digit widths, so the pill does not jitter.
        counter.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        message = pill(context, 16);
        message.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        topLeft.addView(message);
        setCounterPosition(FpsPosition.TOP_LEFT);
    }

    private TextView pill(Context context, int size) {
        TextView view = LauncherScreen.label(context, "", size, 0xffffffff);
        view.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        GradientDrawable glass = new GradientDrawable();
        glass.setColor(0x8c000000);
        glass.setCornerRadius(LauncherScreen.dp(context, 8));
        view.setBackground(glass);
        int side = LauncherScreen.dp(context, 9), edge = LauncherScreen.dp(context, 4);
        view.setPadding(side, edge, side, edge);
        view.setVisibility(GONE);
        return view;
    }

    /** Messages stay at the top left; the counter leads that line only while it is there too. */
    void setCounterPosition(FpsPosition position) {
        if (counter.getParent() != null) ((ViewGroup) counter.getParent()).removeView(counter);
        if (position == FpsPosition.TOP_LEFT) {
            LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(
                    LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
            place.rightMargin = LauncherScreen.dp(getContext(), 8);
            topLeft.addView(counter, 0, place);
        } else {
            addView(counter, new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, position.gravity));
        }
    }

    /** {@code status} is the counter, a line break, then the message; either may be empty. */
    void display(String status) {
        if (status == null) status = "\n";
        if (status.equals(displayed)) return;
        displayed = status;
        int split = status.indexOf('\n');
        String frames = split < 0 ? status : status.substring(0, split);
        show(counter, frames.isEmpty() ? "" : frames + " FPS");
        show(message, split < 0 ? "" : status.substring(split + 1));
    }

    private static void show(TextView view, String text) {
        if (!text.contentEquals(view.getText())) view.setText(text);
        view.setVisibility(text.isEmpty() ? GONE : VISIBLE);
    }
}
