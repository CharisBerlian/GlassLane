package com.genymobile.scrcpy.device;

import com.genymobile.scrcpy.audio.AudioCodec;
import com.genymobile.scrcpy.model.Codec;
import com.genymobile.scrcpy.util.IO;

import android.media.MediaCodec;

import java.io.FileDescriptor;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;

public final class Streamer {

    static final long PACKET_FLAG_SESSION = 1L << 63;
    static final long PACKET_FLAG_CONFIG = 1L << 62;
    static final long PACKET_FLAG_KEY_FRAME = 1L << 61;

    public static final int FRAME_HEADER_SIZE = 12;

    private final StreamWriter writer;
    private final UdpVideoWriter udpWriter;
    private boolean sessionStarted;
    private final Codec codec;
    private final boolean sendStreamMeta;
    private final boolean sendFrameMeta;

    private final ByteBuffer headerBuffer = ByteBuffer.allocateDirect(FRAME_HEADER_SIZE);

    public Streamer(StreamWriter writer, Codec codec, boolean sendCodecMeta, boolean sendFrameMeta) {
        this(writer, codec, sendCodecMeta, sendFrameMeta, null);
    }

    public Streamer(StreamWriter writer, Codec codec, boolean sendCodecMeta, boolean sendFrameMeta, UdpVideoWriter udpWriter) {
        this.udpWriter = udpWriter;
        this.writer = writer;
        this.codec = codec;
        this.sendStreamMeta = sendCodecMeta;
        this.sendFrameMeta = sendFrameMeta;
    }

    public Streamer(FileDescriptor fd, Codec codec, boolean sendCodecMeta, boolean sendFrameMeta) {
        this(new StreamWriter() {
            @Override
            public void writeFully(ByteBuffer buffer) throws IOException {
                IO.writeFully(fd, buffer);
            }

            @Override
            public void writeFully(byte[] buffer, int offset, int len) throws IOException {
                IO.writeFully(fd, buffer, offset, len);
            }

            @Override
            public void writeFully(ByteBuffer first, ByteBuffer second) throws IOException {
                IO.writeFully(fd, first);
                IO.writeFully(fd, second);
            }

            @Override
            public boolean isDirectTcp() {
                return false;
            }
        }, codec, sendCodecMeta, sendFrameMeta);
    }

    public StreamWriter getWriter() {
        return writer;
    }

    public UdpVideoWriter getUdpVideoWriter() {
        return udpWriter;
    }

    public boolean isSendFrameMeta() {
        return sendFrameMeta;
    }

    public Codec getCodec() {
        return codec;
    }

    public void writeAudioHeader() throws IOException {
        if (sendStreamMeta) {
            ByteBuffer buffer = ByteBuffer.allocate(4);
            buffer.putInt(codec.getId());
            buffer.flip();
            writer.writeFully(buffer);
        }
    }

    public void writeVideoHeader() throws IOException {
        if (sendStreamMeta) {
            ByteBuffer buffer = ByteBuffer.allocate(4);
            buffer.putInt(codec.getId());
            buffer.flip();
            writer.writeFully(buffer);
        }
    }

    public void writeDisableStream(boolean error) throws IOException {
        // Writing a specific code as codec-id means that the device disables the stream
        //   code 0: it explicitly disables the stream (because it could not capture audio), scrcpy should continue mirroring video only
        //   code 1: a configuration error occurred, scrcpy must be stopped
        byte[] code = new byte[4];
        if (error) {
            code[3] = 1;
        }
        writer.writeFully(code, 0, code.length);
    }

    public void writePacket(ByteBuffer buffer, long pts, boolean config, boolean keyFrame) throws IOException {
        if (config) {
            if (codec == AudioCodec.OPUS) {
                fixOpusConfigPacket(buffer);
            } else if (codec == AudioCodec.FLAC) {
                fixFlacConfigPacket(buffer);
            }
        }

        if (udpWriter != null) {
            udpWriter.writePacket(buffer, pts, config, keyFrame);
        } else if (sendFrameMeta) {
            headerBuffer.clear();
            fillFrameMeta(headerBuffer, buffer.remaining(), pts, config, keyFrame);
            headerBuffer.flip();
            writer.writeFully(headerBuffer, buffer);
        } else {
            writer.writeFully(buffer);
        }
    }

    public void writePacket(ByteBuffer codecBuffer, MediaCodec.BufferInfo bufferInfo) throws IOException {
        long pts = bufferInfo.presentationTimeUs;
        boolean config = (bufferInfo.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0;
        boolean keyFrame = (bufferInfo.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
        writePacket(codecBuffer, pts, config, keyFrame);
    }

    public void writeSessionMeta(int width, int height, boolean isClientResize) throws IOException {
        if (sendStreamMeta) {
            headerBuffer.clear();

            int flags = (int) (PACKET_FLAG_SESSION >> 32); // set the first bit to 1
            if (isClientResize) {
                flags |= 1;
            }
            headerBuffer.putInt(flags);
            headerBuffer.putInt(width);
            headerBuffer.putInt(height);
            headerBuffer.flip();
            if (udpWriter != null && sessionStarted) {
                udpWriter.writeSessionMeta(headerBuffer);
            } else {
                if (udpWriter != null) {
                    udpWriter.setInitialSessionMeta(headerBuffer);
                    headerBuffer.rewind();
                }
                writer.writeFully(headerBuffer);
                sessionStarted = true;
            }
        }
    }

    public static void fillFrameMeta(ByteBuffer headerBuffer, int packetSize, long pts, boolean config, boolean keyFrame) {
        long ptsAndFlags;
        if (config) {
            ptsAndFlags = PACKET_FLAG_CONFIG; // non-media data packet
        } else {
            ptsAndFlags = pts;
            if (keyFrame) {
                ptsAndFlags |= PACKET_FLAG_KEY_FRAME;
            }
        }

        ByteOrder order = headerBuffer.order();
        headerBuffer.order(ByteOrder.BIG_ENDIAN);
        headerBuffer.putLong(ptsAndFlags);
        headerBuffer.putInt(packetSize);
        headerBuffer.order(order);
    }

    private static void fixOpusConfigPacket(ByteBuffer buffer) throws IOException {
        // Here is an example of the config packet received for an OPUS stream:
        //
        // 00000000  41 4f 50 55 53 48 44 52  13 00 00 00 00 00 00 00  |AOPUSHDR........|
        // -------------- BELOW IS THE PART WE MUST PUT AS EXTRADATA  -------------------
        // 00000010  4f 70 75 73 48 65 61 64  01 01 38 01 80 bb 00 00  |OpusHead..8.....|
        // 00000020  00 00 00                                          |...             |
        // ------------------------------------------------------------------------------
        // 00000020           41 4f 50 55 53  44 4c 59 08 00 00 00 00  |   AOPUSDLY.....|
        // 00000030  00 00 00 a0 2e 63 00 00  00 00 00 41 4f 50 55 53  |.....c.....AOPUS|
        // 00000040  50 52 4c 08 00 00 00 00  00 00 00 00 b4 c4 04 00  |PRL.............|
        // 00000050  00 00 00                                          |...|
        //
        // Each "section" is prefixed by a 64-bit ID and a 64-bit length.
        //
        // <https://developer.android.com/reference/android/media/MediaCodec#CSD>

        if (buffer.remaining() < 16) {
            throw new IOException("Not enough data in OPUS config packet");
        }

        final byte[] opusHeaderId = {'A', 'O', 'P', 'U', 'S', 'H', 'D', 'R'};
        byte[] idBuffer = new byte[8];
        buffer.get(idBuffer);
        if (!Arrays.equals(idBuffer, opusHeaderId)) {
            throw new IOException("OPUS header not found");
        }

        // The size is in native byte-order
        long sizeLong = buffer.getLong();
        if (sizeLong < 0 || sizeLong >= 0x7FFFFFFF) {
            throw new IOException("Invalid block size in OPUS header: " + sizeLong);
        }

        int size = (int) sizeLong;
        if (buffer.remaining() < size) {
            throw new IOException("Not enough data in OPUS header (invalid size: " + size + ")");
        }

        // Set the buffer to point to the OPUS header slice
        buffer.limit(buffer.position() + size);
    }

    private static void fixFlacConfigPacket(ByteBuffer buffer) throws IOException {
        // 00000000  66 4c 61 43 00 00 00 22                           |fLaC..."        |
        // -------------- BELOW IS THE PART WE MUST PUT AS EXTRADATA  -------------------
        // 00000000                           10 00 10 00 00 00 00 00  |        ........|
        // 00000010  00 00 0b b8 02 f0 00 00  00 00 00 00 00 00 00 00  |................|
        // 00000020  00 00 00 00 00 00 00 00  00 00                    |..........      |
        // ------------------------------------------------------------------------------
        // 00000020                                 84 00 00 28 20 00  |          ...( .|
        // 00000030  00 00 72 65 66 65 72 65  6e 63 65 20 6c 69 62 46  |..reference libF|
        // 00000040  4c 41 43 20 31 2e 33 2e  32 20 32 30 32 32 31 30  |LAC 1.3.2 202210|
        // 00000050  32 32 00 00 00 00                                 |22....|
        //
        // <https://developer.android.com/reference/android/media/MediaCodec#CSD>

        if (buffer.remaining() < 8) {
            throw new IOException("Not enough data in FLAC config packet");
        }

        final byte[] flacHeaderId = {'f', 'L', 'a', 'C'};
        byte[] idBuffer = new byte[4];
        buffer.get(idBuffer);
        if (!Arrays.equals(idBuffer, flacHeaderId)) {
            throw new IOException("FLAC header not found");
        }

        // The size is in big-endian
        buffer.order(ByteOrder.BIG_ENDIAN);

        int size = buffer.getInt();
        if (buffer.remaining() < size) {
            throw new IOException("Not enough data in FLAC header (invalid size: " + size + ")");
        }

        // Set the buffer to point to the FLAC header slice
        buffer.limit(buffer.position() + size);
    }
}
