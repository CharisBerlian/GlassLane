package com.genymobile.scrcpy.device;

import com.genymobile.scrcpy.util.Ln;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.DatagramChannel;
import java.util.concurrent.TimeUnit;

/**
 * Receive the requests from the client to send lost datagrams again.
 * <p>
 * Request format: the magic (4 bytes), then for each missing chunk the frame id (4 bytes) and the chunk index (2 bytes, 0xFFFF for the whole
 * frame), then the tag (see {@link UdpAuthenticator}).
 */
final class UdpResender {

    static final int MAGIC = 0x5343554E; // SCUN
    private static final int ENTRY_SIZE = 6;
    private static final int MAX_REQUEST_SIZE = 4 + 128 * ENTRY_SIZE; // without the tag
    private static final int WHOLE_FRAME = 0xFFFF;

    // Do not make a congestion worse: at most ~5 Mbps
    private static final long BUDGET_INTERVAL_NS = TimeUnit.MILLISECONDS.toNanos(100);
    private static final int BUDGET_DATAGRAMS = 50;

    private static final int MAX_SUCCESSIVE_ERRORS = 100;

    private final DatagramChannel channel;
    private final UdpResendHistory history;
    private final UdpAuthenticator authenticator;
    private final ByteBuffer datagram = ByteBuffer.allocateDirect(UdpVideoWriter.MAX_DATAGRAM_SIZE);

    private long budgetStart = System.nanoTime();
    private int budget = BUDGET_DATAGRAMS;

    UdpResender(DatagramChannel channel, UdpResendHistory history, UdpAuthenticator authenticator) {
        this.channel = channel;
        this.history = history;
        this.authenticator = authenticator;
    }

    void start() {
        // It terminates when the channel is closed
        Thread thread = new Thread(this::run, "udp-resender");
        thread.setDaemon(true);
        thread.start();
    }

    private void run() {
        // One extra byte to detect oversized requests
        ByteBuffer request = ByteBuffer.allocateDirect(MAX_REQUEST_SIZE + UdpAuthenticator.TAG_SIZE + 1);
        int errors = 0;
        while (errors < MAX_SUCCESSIVE_ERRORS) {
            try {
                request.clear();
                channel.read(request);
                request.flip();
                handleRequest(request);
                errors = 0;
            } catch (ClosedChannelException e) {
                return;
            } catch (IOException e) {
                // For example "port unreachable"
                ++errors;
            }
        }
        Ln.d("UDP resender stopped after too many errors");
    }

    void handleRequest(ByteBuffer request) throws IOException {
        if (!authenticator.verify(request)) {
            return;
        }
        int size = request.remaining();
        if (size < 4 + ENTRY_SIZE || size > MAX_REQUEST_SIZE || (size - 4) % ENTRY_SIZE != 0 || request.getInt() != MAGIC) {
            // In particular, additional handshake packets may be received
            return;
        }
        while (request.hasRemaining()) {
            int frameId = request.getInt();
            int index = request.getShort() & 0xFFFF;
            if (!resend(frameId, index == WHOLE_FRAME ? -1 : index)) {
                return;
            }
        }
    }

    private boolean resend(int frameId, int index) throws IOException {
        int slot = history.find(frameId, index, 0);
        while (slot != -1) {
            if (!consumeBudget()) {
                return false;
            }
            if (history.copyForResend(slot, frameId, datagram)) {
                UdpVideoWriter.sendDatagram(channel, datagram);
            }
            slot = index == -1 ? history.find(frameId, index, slot + 1) : -1;
        }
        return true;
    }

    private boolean consumeBudget() {
        long now = System.nanoTime();
        if (now - budgetStart >= BUDGET_INTERVAL_NS) {
            budgetStart = now;
            budget = BUDGET_DATAGRAMS;
        }
        if (budget == 0) {
            return false;
        }
        --budget;
        return true;
    }
}
