package com.genymobile.scrcpy.device;

import java.io.IOException;
import java.nio.ByteBuffer;

public interface StreamWriter {
    void writeFully(ByteBuffer buffer) throws IOException;

    void writeFully(byte[] buffer, int offset, int len) throws IOException;

    void writeFully(ByteBuffer first, ByteBuffer second) throws IOException;

    boolean isDirectTcp();
}
