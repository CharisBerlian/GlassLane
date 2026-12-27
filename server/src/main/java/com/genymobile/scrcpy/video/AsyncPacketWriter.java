package com.genymobile.scrcpy.video;

import com.genymobile.scrcpy.device.StreamWriter;
import com.genymobile.scrcpy.device.Streamer;
import com.genymobile.scrcpy.device.UdpVideoWriter;
import com.genymobile.scrcpy.util.Ln;

import android.media.MediaCodec;
import android.os.SystemClock;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;

final class AsyncPacketWriter {

    private static final int SLOT_COUNT = 6;
    private static final int MAX_PENDING_MEDIA_FRAMES = 4;
    private static final int SYNC_INTERVAL_MS = 250;

    private static final class PacketSlot {
        private ByteBuffer buffer = ByteBuffer.allocateDirect(128 * 1024);
        private long pts;
        private boolean config;
        private boolean keyFrame;

        private void copy(ByteBuffer source, boolean sendFrameMeta) {
            int size = source.remaining();
            int needed = size + (sendFrameMeta ? Streamer.FRAME_HEADER_SIZE : 0);
            if (needed > buffer.capacity()) {
                buffer = ByteBuffer.allocateDirect(Math.max(needed, buffer.capacity() * 2));
            }
            buffer.clear();
            if (sendFrameMeta) {
                Streamer.fillFrameMeta(buffer, size, pts, config, keyFrame);
            }
            int position = source.position();
            buffer.put(source);
            source.position(position);
            buffer.flip();
        }
    }

    private final StreamWriter writer;
    private final UdpVideoWriter udpWriter;
    private final boolean sendFrameMeta;
    private final Runnable requestSyncFrame;
    private final Thread thread = new Thread(this::writeLoop, "video-writer");

    // Under this object's monitor, pending excludes the slot currently being written.
    private final ArrayDeque<PacketSlot> pool = new ArrayDeque<>(SLOT_COUNT);
    private final ArrayDeque<PacketSlot> pending = new ArrayDeque<>(SLOT_COUNT);
    private int pendingMediaFrames;
    private boolean closed;
    private volatile IOException writeError;

    private boolean awaitingKeyFrame;
    private long nextSyncTimeMs;

    AsyncPacketWriter(Streamer streamer, Runnable requestSyncFrame) {
        writer = streamer.getWriter();
        udpWriter = streamer.getUdpVideoWriter();
        sendFrameMeta = udpWriter == null && streamer.isSendFrameMeta();
        this.requestSyncFrame = requestSyncFrame;
        for (int i = 0; i < SLOT_COUNT; ++i) {
            pool.addLast(new PacketSlot());
        }
    }

    void start() {
        thread.start();
    }

    private void checkOpen() throws IOException {
        if (writeError != null) {
            throw writeError;
        }
        if (closed) {
            throw new IOException("Video writer closed");
        }
    }

    private void discardPendingMedia() {
        // Rotate the queue once, retaining config packets in their original order.
        for (int i = pending.size(); i > 0; --i) {
            PacketSlot slot = pending.removeFirst();
            if (slot.config) {
                pending.addLast(slot);
            } else {
                pool.addLast(slot);
            }
        }
        pendingMediaFrames = 0;
    }

    private synchronized PacketSlot acquire(boolean config, boolean keyFrame) throws IOException {
        checkOpen();
        if (!config && (awaitingKeyFrame || pendingMediaFrames >= MAX_PENDING_MEDIA_FRAMES)) {
            if (pendingMediaFrames > 0) {
                discardPendingMedia();
                Ln.d("Discarded pending video frames to resync at a key frame");
            }
            awaitingKeyFrame = !keyFrame;
            if (awaitingKeyFrame) {
                return null;
            }
        }

        while (pool.isEmpty()) {
            try {
                wait();
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new IOException("Interrupted waiting for a video buffer", e);
            }
            checkOpen();
        }
        return pool.removeFirst();
    }

    // Single producer. Neither the codec nor the socket is called while holding the queue lock.
    void enqueue(ByteBuffer codecBuffer, MediaCodec.BufferInfo bufferInfo) throws IOException {
        boolean config = (bufferInfo.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0;
        boolean keyFrame = (bufferInfo.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
        PacketSlot slot = acquire(config, keyFrame);
        if (slot == null) {
            long now = SystemClock.elapsedRealtime();
            if (now >= nextSyncTimeMs) {
                nextSyncTimeMs = now + SYNC_INTERVAL_MS;
                requestSyncFrame.run();
            }
            return;
        }

        slot.config = config;
        slot.keyFrame = keyFrame;
        slot.pts = bufferInfo.presentationTimeUs;
        slot.copy(codecBuffer, sendFrameMeta);
        synchronized (this) {
            checkOpen();
            pending.addLast(slot);
            if (!config) {
                ++pendingMediaFrames;
            }
            notifyAll();
        }
    }

    private synchronized PacketSlot take() throws InterruptedException {
        while (pending.isEmpty() && !closed) {
            wait();
        }
        PacketSlot slot = pending.pollFirst();
        if (slot != null && !slot.config) {
            --pendingMediaFrames;
        }
        return slot;
    }

    private void writeLoop() {
        try {
            while (true) {
                PacketSlot slot = take();
                if (slot == null) {
                    return;
                }
                if (udpWriter != null) {
                    udpWriter.writePacket(slot.buffer, slot.pts, slot.config, slot.keyFrame);
                } else {
                    writer.writeFully(slot.buffer);
                }
                synchronized (this) {
                    pool.addLast(slot);
                    notifyAll();
                }
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } catch (IOException e) {
            writeError = e;
        } catch (RuntimeException e) {
            writeError = new IOException("Video writer failed", e);
        } finally {
            synchronized (this) {
                closed = true;
                notifyAll();
            }
        }
    }

    void finishAndClose() throws IOException {
        close(false);
        if (writeError != null) {
            throw writeError;
        }
    }

    void abortAndClose() {
        close(true);
    }

    private void close(boolean abort) {
        synchronized (this) {
            closed = true;
            if (abort) {
                pending.clear();
                pendingMediaFrames = 0;
            }
            notifyAll();
        }
        // Do not interrupt the writer thread: SocketChannel is an InterruptibleChannel, so interrupting a blocking write
        // would permanently close the TCP video socket on a recoverable codec retry. On server shutdown,
        // DesktopConnection.shutdown() unblocks any stuck write cleanly.
        // The next session must not write its header until this writer has exited.
        boolean interrupted = false;
        while (thread.isAlive()) {
            try {
                thread.join();
            } catch (InterruptedException e) {
                interrupted = true;
            }
        }
        if (interrupted) {
            Thread.currentThread().interrupt();
        }
    }
}
