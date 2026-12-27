package com.genymobile.scrcpy.device;

import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/**
 * Sign and check the UDP datagrams, so that nobody else on the network can forge them.
 * <p>
 * Every datagram (in both directions) ends with a tag: the first bytes of the HMAC-SHA256 of everything before it. The key is only received via adb.
 * <p>
 * An instance must be used from a single thread.
 */
final class UdpAuthenticator {

    static final int TAG_SIZE = 16;

    private static final String ALGORITHM = "HmacSHA256";

    private final Mac mac;
    private final byte[] digest;

    UdpAuthenticator(byte[] key) {
        try {
            mac = Mac.getInstance(ALGORITHM);
            mac.init(new SecretKeySpec(key, ALGORITHM));
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException("Could not initialize UDP authentication", e);
        }
        digest = new byte[mac.getMacLength()];
    }

    private void compute(ByteBuffer content) {
        mac.update(content);
        try {
            mac.doFinal(digest, 0);
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException(e);
        }
    }

    /**
     * Append the tag to a datagram being written (it is not flipped).
     */
    void sign(ByteBuffer datagram) {
        datagram.flip();
        compute(datagram);
        datagram.limit(datagram.position() + TAG_SIZE);
        datagram.put(digest, 0, TAG_SIZE);
    }

    /**
     * Check the tag of a datagram ready to be read.
     * <p>
     * On success, the limit is reduced to exclude the tag. On error, the content must be ignored.
     */
    boolean verify(ByteBuffer datagram) {
        int start = datagram.position();
        int end = datagram.limit() - TAG_SIZE;
        if (end <= start) {
            return false;
        }
        datagram.limit(end);
        compute(datagram);
        datagram.limit(end + TAG_SIZE);

        // Do not reveal (by the duration) how many bytes are correct
        int diff = 0;
        for (int i = 0; i < TAG_SIZE; ++i) {
            diff |= digest[i] ^ datagram.get(end + i);
        }

        datagram.position(start);
        datagram.limit(end);
        return diff == 0;
    }
}
