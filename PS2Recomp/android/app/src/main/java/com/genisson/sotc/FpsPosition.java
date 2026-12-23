package com.genisson.sotc;

import android.view.Gravity;

/** Where the frame counter sits. The top centre belongs to the map and menu buttons. */
enum FpsPosition {
    // Same order as game_fps_positions; the names are the stored values.
    TOP_LEFT(Gravity.TOP | Gravity.LEFT), TOP_RIGHT(Gravity.TOP | Gravity.RIGHT),
    BOTTOM_LEFT(Gravity.BOTTOM | Gravity.LEFT), BOTTOM_CENTER(Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL),
    BOTTOM_RIGHT(Gravity.BOTTOM | Gravity.RIGHT);

    final int gravity;
    FpsPosition(int gravity) { this.gravity = gravity; }

    static FpsPosition named(String name) {
        for (FpsPosition position : values()) if (position.name().equals(name)) return position;
        return TOP_LEFT;
    }
}
