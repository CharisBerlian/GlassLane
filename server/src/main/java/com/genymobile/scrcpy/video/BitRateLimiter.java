package com.genymobile.scrcpy.video;

/**
 * Adapt the bit rate requested to the encoder so that the actual one does not exceed the limit.
 * <p>
 * Some encoders exceed the requested bit rate by far (typically twice as much at 120 fps), which causes losses over Wi-Fi.
 */
final class BitRateLimiter {

    private static final long MS = 1_000_000;
    private static final long WINDOW_NS = 200 * MS;
    // After an interruption, do not dilute the next frames in the inactive period
    private static final long MAX_FRAME_INTERVAL_NS = 100 * MS;
    // Let the encoder apply the previous change before measuring again
    private static final long SETTLE_NS = 150 * MS;
    private static final long INCREASE_DELAY_NS = 1000 * MS;

    private static final double SAFETY_MARGIN = 0.92;
    private static final double INCREASE_THRESHOLD = 0.8;
    private static final double INCREASE_FACTOR = 1.1;
    private static final double MAX_DECREASE_FACTOR = 0.4;
    private static final int MIN_DIVISOR = 16;

    private final int limit;
    private int target;

    private boolean measuring;
    private long windowStart;
    private long windowBytes;
    private long lastFrame;
    private long lastDecrease;
    private long settledAt;

    BitRateLimiter(int limit) {
        this.limit = limit;
        this.target = limit;
    }

    /**
     * Return the bit rate to request to the encoder.
     */
    int getTarget() {
        return target;
    }

    /**
     * Must be called on a new encoding session (the target is preserved).
     */
    void restart() {
        measuring = false;
    }

    /**
     * Must be called for every encoded frame.
     *
     * @return {@code true} if the target has changed
     */
    boolean onFrame(int size, boolean keyFrame, long now) {
        if (!measuring || now - lastFrame > MAX_FRAME_INTERVAL_NS || now < settledAt) {
            // The first frame is only the start of the period
            measuring = true;
            windowStart = now;
            windowBytes = 0;
            lastFrame = now;
            return false;
        }

        lastFrame = now;
        if (!keyFrame) {
            // The size of the (rare) key frames says nothing about the quality of the next frames
            windowBytes += size;
        }

        long elapsed = now - windowStart;
        if (elapsed < WINDOW_NS) {
            return false;
        }

        double rate = windowBytes * 8e9 / elapsed;
        windowStart = now;
        windowBytes = 0;

        int newTarget = target;
        if (rate > limit) {
            double factor = Math.max(MAX_DECREASE_FACTOR, SAFETY_MARGIN * limit / rate);
            newTarget = Math.max(limit / MIN_DIVISOR, (int) (target * factor));
            lastDecrease = now;
        } else if (rate < INCREASE_THRESHOLD * limit && rate >= target && now - lastDecrease >= INCREASE_DELAY_NS) {
            // If the rate is lower than the target, then a higher target would be useless now, and harmful once the content becomes complex
            newTarget = (int) Math.min(limit, target * INCREASE_FACTOR);
        }

        if (newTarget == target) {
            return false;
        }

        target = newTarget;
        settledAt = now + SETTLE_NS;
        return true;
    }
}
