package com.genymobile.scrcpy.util;

import com.genymobile.scrcpy.AndroidVersions;
import com.genymobile.scrcpy.BuildConfig;

import android.os.Build;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.channels.ClosedChannelException;
import java.nio.channels.GatheringByteChannel;
import java.nio.channels.WritableByteChannel;
import java.util.Scanner;

public final class IO {
    private IO() {
        // not instantiable
    }

    private static int write(FileDescriptor fd, ByteBuffer from) throws IOException {
        while (true) {
            try {
                return Os.write(fd, from);
            } catch (ErrnoException e) {
                if (e.errno != OsConstants.EINTR) {
                    throw new IOException(e);
                }
            }
        }
    }

    public static void writeFully(FileDescriptor fd, ByteBuffer from) throws IOException {
        if (Build.VERSION.SDK_INT >= AndroidVersions.API_23_ANDROID_6_0) {
            while (from.hasRemaining()) {
                write(fd, from);
            }
        } else {
            // ByteBuffer position is not updated as expected by Os.write() on old Android versions, so
            // handle the position and the remaining bytes manually.
            // See <https://github.com/Genymobile/scrcpy/issues/291>.
            int position = from.position();
            int remaining = from.remaining();
            while (remaining > 0) {
                int w = write(fd, from);
                if (BuildConfig.DEBUG && w < 0) {
                    // w should not be negative, since an exception is thrown on error
                    throw new AssertionError("Os.write() returned a negative value (" + w + ")");
                }
                remaining -= w;
                position += w;
                from.position(position);
            }
        }
    }

    public static void writeFully(FileDescriptor fd, byte[] buffer, int offset, int len) throws IOException {
        writeFully(fd, ByteBuffer.wrap(buffer, offset, len));
    }

    /**
     * Write the whole buffer to a <b>blocking</b> channel.
     */
    public static void writeFully(WritableByteChannel channel, ByteBuffer from) throws IOException {
        while (from.hasRemaining()) {
            checkProgress(channel.write(from));
        }
    }

    /**
     * Write the two buffers to a <b>blocking</b> channel, using gathering writes.
     */
    public static void writeFully(GatheringByteChannel channel, ByteBuffer first, ByteBuffer second) throws IOException {
        ByteBuffer[] buffers = {first, second};
        while (first.hasRemaining() || second.hasRemaining()) {
            checkProgress(channel.write(buffers));
        }
    }

    private static void checkProgress(long written) throws SocketTimeoutException {
        if (written == 0) {
            // A blocking channel only returns 0 if the underlying write() failed with EAGAIN, i.e. if SO_SNDTIMEO expired
            throw new SocketTimeoutException("Send timeout");
        }
    }

    public static String toString(InputStream inputStream) {
        StringBuilder builder = new StringBuilder();
        Scanner scanner = new Scanner(inputStream);
        while (scanner.hasNextLine()) {
            builder.append(scanner.nextLine()).append('\n');
        }
        return builder.toString();
    }

    public static boolean isBrokenPipe(IOException e) {
        if (e instanceof ClosedChannelException) {
            // Includes AsynchronousCloseException and ClosedByInterruptException
            return true;
        }

        Throwable cause = e.getCause();
        if (cause instanceof ErrnoException) {
            int errno = ((ErrnoException) cause).errno;
            if (errno == OsConstants.EPIPE || errno == OsConstants.ECONNRESET) {
                return true;
            }
        }

        // The exceptions thrown by SocketChannel do not expose the errno
        String message = e.getMessage();
        return message != null && (message.contains("Broken pipe") || message.contains("Connection reset") || message.contains("Socket closed"));
    }

    public static boolean isBrokenPipe(Exception e) {
        return e instanceof IOException && isBrokenPipe((IOException) e);
    }

    public static boolean isEAgain(IOException e) {
        if (e instanceof SocketTimeoutException) {
            return true;
        }
        Throwable cause = e.getCause();
        return cause instanceof ErrnoException && ((ErrnoException) cause).errno == OsConstants.EAGAIN;
    }

    public static boolean isEAgain(Throwable e) {
        return e instanceof IOException && isEAgain((IOException) e);
    }
}
