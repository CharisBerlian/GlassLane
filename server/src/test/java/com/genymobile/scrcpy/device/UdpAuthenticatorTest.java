package com.genymobile.scrcpy.device;

import org.junit.Assert;
import org.junit.Test;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public class UdpAuthenticatorTest {

    // The same values are tested on the client side (test_udp_auth.c)
    private static final byte[] KEY = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    private static final byte[] CONTENT = "scrcpy".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] TAG = {0x48, (byte) 0xb9, 0x42, (byte) 0x8a, 0x0b, (byte) 0xbc, 0x08, 0x02, 0x18, 0x37, 0x46, (byte) 0x9f, 0x11, 0x1b,
            0x4b, (byte) 0xf6};

    private static byte[] getSigned() {
        return ByteBuffer.allocate(CONTENT.length + TAG.length).put(CONTENT).put(TAG).array();
    }

    @Test
    public void testSign() {
        UdpAuthenticator authenticator = new UdpAuthenticator(KEY);
        // The result must not depend on the previous ones
        for (int i = 0; i < 2; ++i) {
            ByteBuffer datagram = ByteBuffer.allocateDirect(1360);
            datagram.put(CONTENT);
            authenticator.sign(datagram);
            datagram.flip();
            byte[] signed = new byte[datagram.remaining()];
            datagram.get(signed);
            Assert.assertArrayEquals(getSigned(), signed);
        }
    }

    @Test
    public void testVerify() {
        UdpAuthenticator authenticator = new UdpAuthenticator(KEY);
        byte[] signed = getSigned();
        for (int i = 0; i < 8 * signed.length; ++i) {
            byte[] forged = signed.clone();
            forged[i / 8] ^= 1 << (i % 8);
            Assert.assertFalse(authenticator.verify(ByteBuffer.wrap(forged)));
        }
        for (int i = 0; i < signed.length; ++i) {
            Assert.assertFalse(authenticator.verify(ByteBuffer.wrap(Arrays.copyOf(signed, i))));
        }

        ByteBuffer datagram = ByteBuffer.wrap(signed);
        Assert.assertTrue(authenticator.verify(datagram));
        byte[] content = new byte[datagram.remaining()];
        datagram.get(content);
        Assert.assertArrayEquals(CONTENT, content);

        Assert.assertFalse(new UdpAuthenticator(new byte[16]).verify(ByteBuffer.wrap(signed)));
    }
}
