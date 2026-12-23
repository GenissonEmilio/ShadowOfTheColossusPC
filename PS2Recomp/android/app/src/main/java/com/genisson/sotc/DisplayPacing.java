package com.genisson.sotc;

/** Chooses the display refresh rate for the game window. */
final class DisplayPacing {
    /** The game presents at most 60 pictures a second. */
    static final float GAME_HZ = 60f;

    private DisplayPacing() { }

    /**
     * Returns the index of the mode to request: the current resolution at the
     * lowest refresh rate that still shows every game picture (60 Hz or an
     * exact multiple of it), or -1 to keep the current mode.
     */
    static int preferredMode(int[] widths, int[] heights, float[] rates, int currentWidth, int currentHeight) {
        int best = -1;
        for (int i = 0; i < rates.length; ++i) {
            if (widths[i] != currentWidth || heights[i] != currentHeight) continue;
            float rate = rates[i];
            if (rate < GAME_HZ - 1f) continue;
            float multiple = rate / GAME_HZ;
            if (Math.abs(multiple - Math.round(multiple)) > .05f) continue;
            if (best < 0 || rate < rates[best]) best = i;
        }
        return best;
    }
}
