package com.genymobile.scrcpy.video;

import android.media.MediaCodec;
import android.os.Bundle;
import android.os.SystemClock;

public class CaptureControl {

    public static final int RESET_REASON_TERMINATED = 1;
    public static final int RESET_REASON_DISPLAY_PROPERTIES_CHANGED = 1 << 1;
    public static final int RESET_REASON_CLIENT_RESET = 1 << 2;
    public static final int RESET_REASON_CLIENT_RESIZED = 1 << 3;

    private static final long MIN_SYNC_FRAME_INTERVAL_MS = 100;

    private final Bundle syncFrameParams = new Bundle();
    private long lastSyncFrameTimeMs = -MIN_SYNC_FRAME_INTERVAL_MS;
    private int reset = 0;

    // Current instance of MediaCodec to "interrupt" on reset
    private MediaCodec runningMediaCodec;

    public CaptureControl() {
        syncFrameParams.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
    }

    public synchronized void requestSyncFrame() {
        long now = SystemClock.elapsedRealtime();
        if (runningMediaCodec == null || now - lastSyncFrameTimeMs < MIN_SYNC_FRAME_INTERVAL_MS) {
            return;
        }
        lastSyncFrameTimeMs = now;
        try {
            runningMediaCodec.setParameters(syncFrameParams);
        } catch (IllegalStateException e) {
            // The codec may already be stopping for a reset.
        }
    }

    public synchronized boolean isResetRequested() {
        return reset != 0;
    }

    public synchronized int consumeReset() {
        int value = reset;
        reset = 0;
        return value;
    }

    public synchronized void reset(int reason) {
        assert reason != 0;
        reset |= reason;
        if (runningMediaCodec != null) {
            try {
                runningMediaCodec.signalEndOfInputStream();
            } catch (IllegalStateException e) {
                // ignore
            }
        }
    }

    public synchronized void setRunningMediaCodec(MediaCodec runningMediaCodec) {
        this.runningMediaCodec = runningMediaCodec;
    }
}
