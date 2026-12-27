package com.genymobile.scrcpy.device;

import com.genymobile.scrcpy.util.Ln;

import android.system.ErrnoException;
import android.system.OsConstants;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;

/**
 * Single writer shared across encoder sessions. Each session's async writer is joined before the next session starts.
 */
public final class UdpVideoWriter {

    private static final int MAGIC = 0x53435556; // SCUV
    static final int MAX_DATAGRAM_SIZE = 1360;
    private static final int HEADER_SIZE = 24;
    static final int MAX_CHUNK_DATA = MAX_DATAGRAM_SIZE - HEADER_SIZE - UdpAuthenticator.TAG_SIZE;
    // The client ignores bigger frames
    private static final int MAX_FRAME_SIZE = 16 * 1024 * 1024;

    private final DatagramChannel channel;
    private final UdpResendHistory history; // null if disabled
    private final UdpAuthenticator authenticator;
    private final ByteBuffer datagram = ByteBuffer.allocateDirect(MAX_DATAGRAM_SIZE);
    private final ByteBuffer lastSession = ByteBuffer.allocate(12);
    private boolean hasSessionMeta;
    private ByteBuffer lastConfig;
    private int frameId;

    UdpVideoWriter(DatagramChannel channel, UdpResendHistory history, UdpAuthenticator authenticator) {
        this.channel = channel;
        this.history = history;
        this.authenticator = authenticator;
    }

    void setInitialSessionMeta(ByteBuffer header) {
        lastSession.clear();
        lastSession.put(header);
        lastSession.flip();
        hasSessionMeta = true;
    }

    void writeSessionMeta(ByteBuffer header) throws IOException {
        lastConfig = null; // Never replay a previous encoder's config after a resize.
        setInitialSessionMeta(header);
        int id = ++frameId;
        for (int i = 0; i < 2; ++i) {
            lastSession.rewind();
            sendFrame(lastSession, Streamer.PACKET_FLAG_SESSION, id);
        }
    }

    public void writePacket(ByteBuffer payload, long pts, boolean config, boolean keyFrame) throws IOException {
        if (config) {
            if (lastConfig == null || lastConfig.capacity() < payload.remaining()) {
                lastConfig = ByteBuffer.allocate(payload.remaining());
            }
            lastConfig.clear();
            lastConfig.put(payload);
            lastConfig.flip();
            sendFrame(lastConfig, Streamer.PACKET_FLAG_CONFIG, ++frameId);
            return;
        }

        long ptsFlags = pts & (Streamer.PACKET_FLAG_KEY_FRAME - 1);
        if (keyFrame) {
            if (hasSessionMeta) {
                lastSession.rewind();
                sendFrame(lastSession, Streamer.PACKET_FLAG_SESSION, ++frameId);
            }
            if (lastConfig != null) {
                lastConfig.rewind();
                sendFrame(lastConfig, Streamer.PACKET_FLAG_CONFIG, ++frameId);
            }
            ptsFlags |= Streamer.PACKET_FLAG_KEY_FRAME;
        }
        sendFrame(payload, ptsFlags, ++frameId);
    }

    private void sendFrame(ByteBuffer payload, long ptsFlags, int id) throws IOException {
        int size = payload.remaining();
        if (size > MAX_FRAME_SIZE) {
            throw new IOException("UDP video packet too large: " + size);
        }
        int count = Math.max(1, (size + MAX_CHUNK_DATA - 1) / MAX_CHUNK_DATA);
        int limit = payload.limit();
        for (int index = 0; index < count; ++index) {
            datagram.clear();
            datagram.putInt(MAGIC);
            datagram.putInt(id);
            datagram.putShort((short) index);
            datagram.putShort((short) count);
            datagram.putLong(ptsFlags);
            datagram.putInt(size);
            payload.limit(payload.position() + Math.min(MAX_CHUNK_DATA, payload.remaining()));
            datagram.put(payload);
            payload.limit(limit);
            authenticator.sign(datagram);
            datagram.flip();
            if (history != null) {
                history.store(id, index, datagram);
            }
            sendDatagram(channel, datagram);
        }
    }

    static void sendDatagram(DatagramChannel channel, ByteBuffer datagram) throws IOException {
        try {
            if (channel.write(datagram) == 0) {
                Ln.d("Dropped UDP video datagram: send buffer full");
            }
        } catch (IOException e) {
            for (Throwable cause = e.getCause(); cause != null; cause = cause.getCause()) {
                if (cause instanceof ErrnoException) {
                    int errno = ((ErrnoException) cause).errno;
                    if (errno == OsConstants.ENOBUFS || errno == OsConstants.EAGAIN) {
                        Ln.d("Dropped UDP video datagram: " + e.getMessage());
                        return;
                    }
                }
            }
            // Some Android NIO implementations expose only the native strerror text.
            String message = e.getMessage();
            if (message != null && (message.contains("ENOBUFS") || message.contains("EAGAIN") || message.contains("No buffer space available")
                    || message.contains("Resource temporarily unavailable"))) {
                Ln.d("Dropped UDP video datagram: " + message);
                return;
            }
            throw e;
        }
    }
}
