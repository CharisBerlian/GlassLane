package com.genymobile.scrcpy.video;

import org.junit.Assert;
import org.junit.Test;

public class BitRateLimiterTest {

    private static final int LIMIT = 12_000_000;
    private static final long FRAME_NS = 1_000_000_000L / 120;

    private final BitRateLimiter limiter = new BitRateLimiter(LIMIT);
    private long now = 1;

    /**
     * Simulate an encoder exceeding the requested bit rate.
     *
     * @param overshoot the ratio between the actual and the requested bit rates
     * @param min the bit rate that the encoder always reaches
     * @param max the bit rate necessary for the best quality
     * @return the average bit rate during the last half of the period
     */
    private double run(double seconds, double overshoot, double min, double max) {
        int frames = (int) (seconds * 120);
        double bits = 0;
        int count = 0;
        for (int i = 0; i < frames; ++i) {
            now += FRAME_NS;
            double rate = Math.min(max, Math.max(min, limiter.getTarget() * overshoot));
            limiter.onFrame((int) (rate / 120 / 8), false, now);
            if (i >= frames / 2) {
                bits += rate;
                ++count;
            }
        }
        return bits / count;
    }

    @Test
    public void testAccurateEncoder() {
        run(10, 1, 0, 100e6);
        Assert.assertTrue(limiter.getTarget() >= 0.9 * LIMIT);
    }

    @Test
    public void testOvershoot() {
        for (double overshoot : new double[] {1.5, 2, 5}) {
            double rate = run(10, overshoot, 0, 100e6);
            Assert.assertTrue("rate: " + rate, rate <= LIMIT);
            Assert.assertTrue("rate: " + rate, rate >= 0.75 * LIMIT);
        }
    }

    @Test
    public void testFastDecrease() {
        // Twice the limit must be corrected in less than 500 ms
        run(0.5, 2, 0, 100e6);
        Assert.assertTrue(limiter.getTarget() * 2 <= LIMIT);
    }

    @Test
    public void testSimpleContentDoesNotIncrease() {
        run(5, 2, 0, 100e6);
        int target = limiter.getTarget();
        run(30, 2, 0, 2e6);
        Assert.assertEquals(target, limiter.getTarget());
        // So that the limit is respected immediately when the content becomes complex again
        Assert.assertTrue(run(0.2, 2, 0, 100e6) <= LIMIT);
    }

    @Test
    public void testRecovery() {
        run(5, 5, 0, 100e6);
        Assert.assertTrue(limiter.getTarget() < LIMIT / 4);
        double rate = run(20, 1.2, 0, 100e6);
        Assert.assertTrue("rate: " + rate, rate >= 0.75 * LIMIT && rate <= LIMIT);
    }

    @Test
    public void testMinTarget() {
        run(60, 1, 50e6, 100e6);
        Assert.assertEquals(LIMIT / 16, limiter.getTarget());
    }

    @Test
    public void testInterruptionAndKeyFrames() {
        // Rare big frames are not a high bit rate
        for (int i = 0; i < 50; ++i) {
            now += 1_000_000_000L;
            Assert.assertFalse(limiter.onFrame(500_000, false, now));
        }
        for (int i = 0; i < 1200; ++i) {
            now += FRAME_NS;
            boolean keyFrame = i % 30 == 0;
            Assert.assertFalse(limiter.onFrame(keyFrame ? 300_000 : 5000, keyFrame, now));
        }
        limiter.restart();
        Assert.assertEquals(LIMIT, limiter.getTarget());
    }
}
