package com.genymobile.scrcpy.device;

import org.junit.Assert;
import org.junit.Test;

import java.io.IOException;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.util.Arrays;

public class UdpVideoWriterTest {

    private static final byte[] KEY = new byte[16];

    private static void checkChunk(DatagramSocket socket, int id, int index, int count, long flags, int size, byte[] expected) throws IOException {
        DatagramPacket packet = new DatagramPacket(new byte[1500], 1500);
        socket.receive(packet);
        Assert.assertEquals(24 + expected.length + UdpAuthenticator.TAG_SIZE, packet.getLength());
        Assert.assertTrue(packet.getLength() <= UdpVideoWriter.MAX_DATAGRAM_SIZE);
        ByteBuffer buffer = ByteBuffer.wrap(packet.getData(), 0, packet.getLength());
        Assert.assertTrue(new UdpAuthenticator(KEY).verify(buffer));
        Assert.assertEquals(0x53435556, buffer.getInt());
        Assert.assertEquals(id, buffer.getInt());
        Assert.assertEquals(index, buffer.getShort());
        Assert.assertEquals(count, buffer.getShort());
        Assert.assertEquals(flags, buffer.getLong());
        Assert.assertEquals(size, buffer.getInt());
        byte[] actual = new byte[expected.length];
        buffer.get(actual);
        Assert.assertArrayEquals(expected, actual);
    }

    @Test
    public void testRecoveryAndResize() throws IOException {
        try (DatagramSocket receiver = new DatagramSocket(0, InetAddress.getLoopbackAddress()); DatagramChannel sender = DatagramChannel.open()) {
            receiver.setSoTimeout(2000);
            sender.connect(receiver.getLocalSocketAddress());
            UdpVideoWriter writer = new UdpVideoWriter(sender, null, new UdpAuthenticator(KEY));
            byte[] config = {1, 2, 3};
            writer.writePacket(ByteBuffer.wrap(config.clone()), 0, true, false);
            checkChunk(receiver, 1, 0, 1, 1L << 62, 3, config);

            byte[] frame = new byte[1321];
            frame[0] = 9;
            frame[1320] = 10;
            writer.writePacket(ByteBuffer.wrap(frame), 123, false, true);
            checkChunk(receiver, 2, 0, 1, 1L << 62, 3, config);
            checkChunk(receiver, 3, 0, 2, (1L << 61) | 123, 1321, Arrays.copyOf(frame, 1320));
            checkChunk(receiver, 3, 1, 2, (1L << 61) | 123, 1321, new byte[] {10});

            byte[] session = ByteBuffer.allocate(12).putInt(0x80000001).putInt(800).putInt(600).array();
            writer.writeSessionMeta(ByteBuffer.wrap(session));
            checkChunk(receiver, 4, 0, 1, 1L << 63, 12, session);
            checkChunk(receiver, 4, 0, 1, 1L << 63, 12, session);
            writer.writePacket(ByteBuffer.wrap(new byte[] {7}), 456, false, true);
            checkChunk(receiver, 5, 0, 1, 1L << 63, 12, session);
            checkChunk(receiver, 6, 0, 1, (1L << 61) | 456, 1, new byte[] {7});
        }
    }

    private static ByteBuffer createRequest(int... entries) {
        ByteBuffer request = ByteBuffer.allocate(4 + entries.length / 2 * 6 + UdpAuthenticator.TAG_SIZE).putInt(UdpResender.MAGIC);
        for (int i = 0; i < entries.length; i += 2) {
            request.putInt(entries[i]).putShort((short) entries[i + 1]);
        }
        new UdpAuthenticator(KEY).sign(request);
        request.flip();
        return request;
    }

    @Test
    public void testResend() throws IOException {
        try (DatagramSocket receiver = new DatagramSocket(0, InetAddress.getLoopbackAddress()); DatagramChannel sender = DatagramChannel.open()) {
            receiver.setSoTimeout(2000);
            sender.connect(receiver.getLocalSocketAddress());
            UdpResendHistory history = new UdpResendHistory(UdpVideoWriter.MAX_DATAGRAM_SIZE);
            UdpVideoWriter writer = new UdpVideoWriter(sender, history, new UdpAuthenticator(KEY));
            byte[] first = {1};
            byte[] frame = new byte[1321];
            frame[0] = 9;
            frame[1320] = 10;
            writer.writePacket(ByteBuffer.wrap(first), 100, false, false);
            writer.writePacket(ByteBuffer.wrap(frame), 200, false, false);
            checkChunk(receiver, 1, 0, 1, 100, 1, first);
            checkChunk(receiver, 2, 0, 2, 200, 1321, Arrays.copyOf(frame, 1320));
            checkChunk(receiver, 2, 1, 2, 200, 1321, new byte[] {10});

            UdpResender resender = new UdpResender(sender, history, new UdpAuthenticator(KEY));
            // Unknown frames and invalid requests are ignored
            resender.handleRequest(createRequest(42, 0));
            resender.handleRequest(ByteBuffer.wrap(new byte[16]));
            ByteBuffer forged = createRequest(1, 0);
            forged.put(forged.limit() - 1, (byte) (forged.get(forged.limit() - 1) + 1));
            resender.handleRequest(forged);
            resender.handleRequest(createRequest(2, 1, 1, 0xFFFF, 2, 0xFFFF));
            checkChunk(receiver, 2, 1, 2, 200, 1321, new byte[] {10});
            checkChunk(receiver, 1, 0, 1, 100, 1, first);
            checkChunk(receiver, 2, 0, 2, 200, 1321, Arrays.copyOf(frame, 1320));
            checkChunk(receiver, 2, 1, 2, 200, 1321, new byte[] {10});

            // The oldest datagrams are forgotten
            for (int i = 0; i < UdpResendHistory.CAPACITY - 1; ++i) {
                history.store(1000 + i, 0, ByteBuffer.wrap(first));
            }
            Assert.assertEquals(-1, history.find(1, 0, 0));
            Assert.assertEquals(-1, history.find(2, 0, 0));
            Assert.assertNotEquals(-1, history.find(2, 1, 0));
        }
    }
}
