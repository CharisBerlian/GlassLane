package com.genymobile.scrcpy.device;

import java.nio.ByteBuffer;

/**
 * Keep the last datagrams sent, so that the client can request them again.
 */
final class UdpResendHistory {

    // About 500 ms of video at 8 Mbps
    static final int CAPACITY = 384;

    private static final int MAX_RESENDS = 4;

    private final int slotSize;
    private final ByteBuffer storage;
    private final int[] frameIds = new int[CAPACITY];
    private final int[] indexes = new int[CAPACITY];
    private final int[] lengths = new int[CAPACITY]; // 0 if empty
    private final int[] resends = new int[CAPACITY];
    private int next;

    UdpResendHistory(int slotSize) {
        this.slotSize = slotSize;
        storage = ByteBuffer.allocateDirect(CAPACITY * slotSize);
    }

    /**
     * Store a datagram (its position and limit are not modified).
     */
    synchronized void store(int frameId, int index, ByteBuffer datagram) {
        ByteBuffer source = datagram.duplicate();
        int slot = next;
        next = (next + 1) % CAPACITY;
        lengths[slot] = source.remaining();
        frameIds[slot] = frameId;
        indexes[slot] = index;
        resends[slot] = 0;
        storage.clear();
        storage.position(slot * slotSize);
        storage.put(source);
    }

    /**
     * Find the next slot (from {@code from}, inclusive) containing a chunk of this frame, or -1 if there is none.
     *
     * @param index the chunk index, or -1 for any chunk
     */
    synchronized int find(int frameId, int index, int from) {
        for (int slot = from; slot < CAPACITY; ++slot) {
            if (lengths[slot] != 0 && frameIds[slot] == frameId && (index == -1 || indexes[slot] == index)) {
                return slot;
            }
        }
        return -1;
    }

    /**
     * Copy a datagram to be sent again.
     *
     * @return {@code false} if it has been overwritten in the meantime, or if it has already been sent again too many times
     */
    synchronized boolean copyForResend(int slot, int frameId, ByteBuffer target) {
        if (lengths[slot] == 0 || frameIds[slot] != frameId || resends[slot] >= MAX_RESENDS) {
            return false;
        }
        ++resends[slot];
        storage.clear();
        storage.position(slot * slotSize);
        storage.limit(slot * slotSize + lengths[slot]);
        target.clear();
        target.put(storage);
        target.flip();
        return true;
    }
}
