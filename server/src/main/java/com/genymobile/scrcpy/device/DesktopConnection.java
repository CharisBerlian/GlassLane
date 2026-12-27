package com.genymobile.scrcpy.device;

import com.genymobile.scrcpy.AndroidVersions;
import com.genymobile.scrcpy.Options;
import com.genymobile.scrcpy.control.ControlChannel;
import com.genymobile.scrcpy.util.IO;
import com.genymobile.scrcpy.util.Ln;
import com.genymobile.scrcpy.util.StringUtils;

import android.annotation.TargetApi;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.system.StructTimeval;

import java.io.Closeable;
import java.io.FileDescriptor;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketException;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.channels.ServerSocketChannel;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

public final class DesktopConnection implements Closeable {

    private static final int DEVICE_NAME_FIELD_LENGTH = 64;

    private static final String SOCKET_NAME_PREFIX = "scrcpy";

    private static final int SEND_TIMEOUT_MS = 10000;

    // Maximum delay for a thread waiting for a connection to notice that the other one won
    private static final int ACCEPT_POLL_INTERVAL_MS = 50;

    // Once the first direct TCP socket is accepted, the client is expected to open the other ones immediately
    private static final int DIRECT_TCP_ACCEPT_TIMEOUT_MS = 5000;

    private static final int AUTH_TIMEOUT_MS = 2000;
    private static final int UDP_HELLO_TIMEOUT_MS = 5000;
    private static final int TCP_AUTH_MAGIC = 0x53434454; // SCDT
    private static final int UDP_HELLO_MAGIC = 0x53435544; // SCUD
    private static final int UDP_ACK_MAGIC = 0x53435541; // SCUA
    private static final int UDP_HANDSHAKE_SIZE = 16 + UdpAuthenticator.TAG_SIZE;

    private DatagramChannel udpChannel;
    private UdpVideoWriter udpWriter;
    private boolean hasDirectAuthToken;

    private final StreamSocket videoSocket;
    private final StreamSocket audioSocket;
    private final StreamSocket controlSocket;
    private final ControlChannel controlChannel;

    private DesktopConnection(StreamSocket videoSocket, StreamSocket audioSocket, StreamSocket controlSocket, ControlChannel controlChannel) {
        this.videoSocket = videoSocket;
        this.audioSocket = audioSocket;
        this.controlSocket = controlSocket;
        this.controlChannel = controlChannel;
    }

    private static String getSocketName(int scid) {
        if (scid == -1) {
            // If no SCID is set, use "scrcpy" to simplify using scrcpy-server alone
            return SOCKET_NAME_PREFIX;
        }

        return SOCKET_NAME_PREFIX + String.format("_%08x", scid);
    }

    public static DesktopConnection open(Options options) throws IOException {
        int port = options.getDirectTcpPort();
        boolean udp = options.isDirectUdp() && options.getVideo();
        if (udp && port == 0) {
            throw new IOException("Direct UDP requires a direct TCP port");
        }
        if (udp && options.getDirectUdpKey() == null) {
            throw new IOException("Direct UDP requires a key");
        }
        Long token = options.hasDirectAuthToken() && port > 0 ? options.getDirectAuthToken() : null;
        boolean forward = options.isTunnelForward() || token != null || udp;
        String name = getSocketName(options.getScid());
        SocketSource source = forward ? new ForwardSocketSource(name, port, token) : new ReverseSocketSource(name);
        DesktopConnection connection = open(source, options.getVideo(), options.getAudio(), options.getControl(),
                forward && options.getSendDummyByte());
        if (udp) {
            try {
                connection.openUdp(port, token != null, options.getDirectUdpPriority());
            } catch (IOException | RuntimeException e) {
                connection.close();
                throw e;
            }
        }
        return connection;
    }

    public static DesktopConnection open(int scid, boolean tunnelForward, boolean video, boolean audio, boolean control, boolean sendDummyByte)
            throws IOException {
        return open(scid, tunnelForward, 0, video, audio, control, sendDummyByte);
    }

    /**
     * Open the sockets to communicate with the client.
     *
     * @param directTcpPort if {@code tunnelForward} is set, also accept direct TCP connections (without adb tunnel) on this port (0 to disable)
     */
    public static DesktopConnection open(int scid, boolean tunnelForward, int directTcpPort, boolean video, boolean audio, boolean control,
            boolean sendDummyByte) throws IOException {
        String socketName = getSocketName(scid);

        SocketSource source = tunnelForward ? new ForwardSocketSource(socketName, directTcpPort, null) : new ReverseSocketSource(socketName);
        return open(source, video, audio, control, tunnelForward && sendDummyByte);
    }

    private static DesktopConnection open(SocketSource sockets, boolean video, boolean audio, boolean control, boolean dummyBytePending)
            throws IOException {
        StreamSocket videoSocket = null;
        StreamSocket audioSocket = null;
        StreamSocket controlSocket = null;
        try (SocketSource source = sockets) {
            // On adb forward (or direct TCP), send one byte on the first socket so the client may read() to detect a connection error
            if (video) {
                videoSocket = source.next(SocketType.VIDEO);
                if (dummyBytePending) {
                    writeDummyByte(videoSocket);
                    dummyBytePending = false;
                }
            }
            if (audio) {
                audioSocket = source.next(SocketType.AUDIO);
                if (dummyBytePending) {
                    writeDummyByte(audioSocket);
                    dummyBytePending = false;
                }
            }
            ControlChannel controlChannel = null;
            if (control) {
                controlSocket = source.next(SocketType.CONTROL);
                if (dummyBytePending) {
                    writeDummyByte(controlSocket);
                }
                controlChannel = controlSocket.createControlChannel();
            }

            return new DesktopConnection(videoSocket, audioSocket, controlSocket, controlChannel);
        } catch (IOException | RuntimeException e) {
            closeSocket(videoSocket);
            closeSocket(audioSocket);
            closeSocket(controlSocket);
            throw e;
        }
    }

    private static void writeDummyByte(StreamSocket socket) throws IOException {
        socket.getWriter().writeFully(new byte[1], 0, 1);
    }

    private StreamSocket getFirstSocket() {
        if (videoSocket != null) {
            return videoSocket;
        }
        if (audioSocket != null) {
            return audioSocket;
        }
        return controlSocket;
    }

    private void openUdp(int port, boolean authenticated, UdpPriority priority) throws IOException {
        if (!(videoSocket instanceof TcpStreamSocket)) {
            throw new IOException("Direct UDP requires a TCP video connection");
        }
        hasDirectAuthToken = authenticated;
        udpChannel = DatagramChannel.open();
        DatagramSocket socket = udpChannel.socket();
        socket.setReuseAddress(true);
        socket.setSendBufferSize(priority.getSendBufferSize());
        try {
            socket.setTrafficClass(priority.getTrafficClass());
        } catch (SocketException e) {
            Ln.w("Could not set UDP video traffic class: " + e.getMessage());
        }
        socket.bind(new InetSocketAddress(port));
        Ln.i("Direct UDP video priority: " + priority.getName() + " (send buffer: " + socket.getSendBufferSize() / 1024 + " KB)");
    }

    private static void awaitReady(Selector selector, long deadline, String operation) throws IOException {
        long remainingNs = deadline - System.nanoTime();
        if (remainingNs <= 0) {
            throw new SocketTimeoutException("Timeout waiting for " + operation);
        }
        // Never pass 0, it would block indefinitely.
        selector.select(TimeUnit.NANOSECONDS.toMillis(remainingNs) + 1);
        selector.selectedKeys().clear();
    }

    public void handshakeUdp(int scid, long authToken, byte[] key, boolean resend) throws IOException {
        UdpAuthenticator authenticator = new UdpAuthenticator(key);
        InetAddress remoteAddr = ((TcpStreamSocket) videoSocket).channel.socket().getInetAddress();
        // One extra byte so oversized datagrams cannot be mistaken for valid hellos after truncation.
        ByteBuffer packet = ByteBuffer.allocate(UDP_HANDSHAKE_SIZE + 1);
        InetSocketAddress clientUdpAddr;
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(UDP_HELLO_TIMEOUT_MS);
        udpChannel.configureBlocking(false);
        try (Selector selector = Selector.open()) {
            udpChannel.register(selector, SelectionKey.OP_READ);
            while (true) {
                awaitReady(selector, deadline, "UDP hello");
                packet.clear();
                clientUdpAddr = (InetSocketAddress) udpChannel.receive(packet);
                if (clientUdpAddr == null || !remoteAddr.equals(clientUdpAddr.getAddress()) || packet.position() != UDP_HANDSHAKE_SIZE) {
                    continue;
                }
                packet.flip();
                if (!authenticator.verify(packet) || packet.getInt() != UDP_HELLO_MAGIC) {
                    continue;
                }
                long token = packet.getLong();
                if ((!hasDirectAuthToken || token == authToken) && packet.getInt() == scid) {
                    break;
                }
            }
        }
        udpChannel.configureBlocking(true);
        udpChannel.connect(clientUdpAddr);
        // Same content, except the magic
        packet.clear();
        packet.putInt(0, UDP_ACK_MAGIC);
        packet.position(UDP_HANDSHAKE_SIZE - UdpAuthenticator.TAG_SIZE);
        authenticator.sign(packet);
        for (int i = 0; i < 3; ++i) {
            packet.rewind();
            udpChannel.write(packet);
        }
        Ln.i("Direct UDP video connected to " + clientUdpAddr.getAddress().getHostAddress() + ":" + clientUdpAddr.getPort());
        UdpResendHistory history = null;
        if (resend) {
            history = new UdpResendHistory(UdpVideoWriter.MAX_DATAGRAM_SIZE);
            new UdpResender(udpChannel, history, new UdpAuthenticator(key)).start();
            Ln.i("Direct UDP video resend enabled");
        }
        udpWriter = new UdpVideoWriter(udpChannel, history, authenticator);
    }

    public UdpVideoWriter getUdpVideoWriter() {
        return udpWriter;
    }

    public void monitorVideoDisconnect(Runnable onDisconnect) {
        SocketChannel channel = ((TcpStreamSocket) videoSocket).channel;
        Thread monitor = new Thread(() -> {
            ByteBuffer buffer = ByteBuffer.allocate(64);
            try {
                while (channel.read(buffer) != -1) {
                    buffer.clear();
                }
            } catch (IOException e) {
                Ln.d("UDP client disconnected: " + e.getMessage());
            } finally {
                onDisconnect.run();
            }
        }, "video-disconnect");
        monitor.setDaemon(true);
        monitor.start();
    }

    public void shutdown() {
        if (udpChannel != null) {
            closeQuietly(udpChannel);
        }
        shutdownSocket(videoSocket);
        shutdownSocket(audioSocket);
        shutdownSocket(controlSocket);
    }

    private static void shutdownSocket(StreamSocket socket) {
        if (socket == null) {
            return;
        }
        // Both directions must be shut down (to unblock any reader or writer), even if one fails.
        // Errors are expected if the client is already disconnected.
        try {
            socket.shutdownInput();
        } catch (IOException | RuntimeException e) {
            Ln.d("Could not shut down socket input: " + e.getMessage());
        }
        try {
            socket.shutdownOutput();
        } catch (IOException | RuntimeException e) {
            Ln.d("Could not shut down socket output: " + e.getMessage());
        }
    }

    @Override
    public void close() {
        if (udpChannel != null) {
            closeQuietly(udpChannel);
        }
        closeSocket(videoSocket);
        closeSocket(audioSocket);
        closeSocket(controlSocket);
    }

    private static void closeSocket(StreamSocket socket) {
        if (socket != null) {
            closeQuietly(socket);
        }
    }

    private static void closeQuietly(Closeable closeable) {
        try {
            closeable.close();
        } catch (IOException | RuntimeException e) {
            Ln.w("Could not close socket: " + e.getMessage());
        }
    }

    public void sendDeviceMeta(String deviceName) throws IOException {
        byte[] buffer = new byte[DEVICE_NAME_FIELD_LENGTH];

        byte[] deviceNameBytes = deviceName.getBytes(StandardCharsets.UTF_8);
        int len = StringUtils.getUtf8TruncationIndex(deviceNameBytes, DEVICE_NAME_FIELD_LENGTH - 1);
        System.arraycopy(deviceNameBytes, 0, buffer, 0, len);
        // byte[] are always 0-initialized in java, no need to set '\0' explicitly

        getFirstSocket().getWriter().writeFully(buffer, 0, buffer.length);
    }

    public StreamWriter getVideoWriter() {
        return videoSocket != null ? videoSocket.getWriter() : null;
    }

    public StreamWriter getAudioWriter() {
        return audioSocket != null ? audioSocket.getWriter() : null;
    }

    public ControlChannel getControlChannel() {
        return controlChannel;
    }

    private enum SocketType {
        VIDEO(0x88, 256 * 1024, true), // DSCP AF41 (WMM AC_VI)
        AUDIO(0xB8, 64 * 1024, true), // DSCP EF (WMM AC_VO)
        CONTROL(0xB8, 64 * 1024, false); // DSCP EF (WMM AC_VO)

        private final int trafficClass;
        private final int sendBufferSize;
        private final boolean sendTimeout;

        SocketType(int trafficClass, int sendBufferSize, boolean sendTimeout) {
            this.trafficClass = trafficClass;
            this.sendBufferSize = sendBufferSize;
            this.sendTimeout = sendTimeout;
        }
    }

    /**
     * A connected socket, either local (via an adb tunnel) or direct TCP.
     */
    private interface StreamSocket extends Closeable {
        StreamWriter getWriter();

        ControlChannel createControlChannel() throws IOException;

        void shutdownInput() throws IOException;

        void shutdownOutput() throws IOException;
    }

    private static final class LocalStreamSocket implements StreamSocket {

        private final LocalSocket socket;
        private final StreamWriter writer;

        private LocalStreamSocket(LocalSocket socket) {
            this.socket = socket;
            this.writer = new LocalStreamWriter(socket.getFileDescriptor());
        }

        /**
         * Configure and wrap the socket (on error, the socket is closed).
         */
        static LocalStreamSocket create(LocalSocket socket, SocketType type) throws IOException {
            try {
                if (type.sendTimeout) {
                    // setSoTimeout() sets both SO_RCVTIMEO and SO_SNDTIMEO (only SO_SNDTIMEO matters, nothing is read from these sockets)
                    socket.setSoTimeout(SEND_TIMEOUT_MS);
                }
                return new LocalStreamSocket(socket);
            } catch (IOException | RuntimeException e) {
                socket.close();
                throw e;
            }
        }

        @Override
        public StreamWriter getWriter() {
            return writer;
        }

        @Override
        public ControlChannel createControlChannel() throws IOException {
            return new ControlChannel(socket);
        }

        @Override
        public void shutdownInput() throws IOException {
            socket.shutdownInput();
        }

        @Override
        public void shutdownOutput() throws IOException {
            socket.shutdownOutput();
        }

        @Override
        public void close() throws IOException {
            socket.close();
        }
    }

    private static final class LocalStreamWriter implements StreamWriter {

        private static final int MIN_CAPACITY = 64 * 1024;

        private final FileDescriptor fd;
        private ByteBuffer combined; // lazily allocated

        LocalStreamWriter(FileDescriptor fd) {
            this.fd = fd;
        }

        @Override
        public synchronized void writeFully(ByteBuffer buffer) throws IOException {
            IO.writeFully(fd, buffer);
        }

        @Override
        public synchronized void writeFully(byte[] buffer, int offset, int len) throws IOException {
            IO.writeFully(fd, buffer, offset, len);
        }

        @Override
        public synchronized void writeFully(ByteBuffer first, ByteBuffer second) throws IOException {
            // Copy to a single buffer to send everything in a single syscall
            int size = first.remaining() + second.remaining();
            if (combined == null || combined.capacity() < size) {
                // Add some margin to avoid reallocating for each slightly bigger packet
                combined = ByteBuffer.allocateDirect(Math.max(MIN_CAPACITY, size + size / 2));
            }
            combined.clear();
            combined.put(first);
            combined.put(second);
            combined.flip();
            IO.writeFully(fd, combined);
        }

        @Override
        public boolean isDirectTcp() {
            return false;
        }
    }

    private static final class TcpStreamSocket implements StreamSocket {

        private final SocketChannel channel;
        private final StreamWriter writer;
        private ParcelFileDescriptor pfd; // only used to configure the send timeout

        private TcpStreamSocket(SocketChannel channel) {
            this.channel = channel;
            this.writer = new TcpStreamWriter(channel);
        }

        /**
         * Configure and wrap the channel (on error, the channel is closed).
         */
        static TcpStreamSocket create(SocketChannel channel, SocketType type) throws IOException {
            try {
                TcpStreamSocket socket = new TcpStreamSocket(channel);
                socket.configure(type);
                return socket;
            } catch (IOException | RuntimeException e) {
                closeQuietly(channel);
                throw e;
            }
        }

        private void configure(SocketType type) throws IOException {
            channel.configureBlocking(true);
            Socket socket = channel.socket();
            socket.setTcpNoDelay(true);
            socket.setKeepAlive(true);
            try {
                socket.setTrafficClass(type.trafficClass);
                socket.setSendBufferSize(type.sendBufferSize);
            } catch (SocketException e) {
                // These are only optimizations
                Ln.w("Could not configure direct TCP socket: " + e.getMessage());
            }
            // Os.setsockoptTimeval() is not available before Android 10
            if (type.sendTimeout && Build.VERSION.SDK_INT >= AndroidVersions.API_29_ANDROID_10) {
                setSendTimeout(socket);
            }
        }

        @TargetApi(AndroidVersions.API_29_ANDROID_10)
        private void setSendTimeout(Socket socket) {
            try {
                // Since Android 10, fromSocket() duplicates the file descriptor, but the socket options are shared. Keep the instance until the
                // socket is closed, so that neither close() nor its finalizer could impact the socket while it is in use.
                pfd = ParcelFileDescriptor.fromSocket(socket);
                Os.setsockoptTimeval(pfd.getFileDescriptor(), OsConstants.SOL_SOCKET, OsConstants.SO_SNDTIMEO,
                        StructTimeval.fromMillis(SEND_TIMEOUT_MS));
            } catch (Throwable t) {
                Ln.w("Could not set send timeout on direct TCP socket: " + t.getMessage());
            }
        }

        @Override
        public StreamWriter getWriter() {
            return writer;
        }

        @Override
        public ControlChannel createControlChannel() {
            // Do not use the streams from channel.socket(): they hold channel.blockingLock() during blocking calls, so a device message could not
            // be written until the pending read of the next control message returns
            return new ControlChannel(new ChannelInputStream(channel), new WriterOutputStream(writer));
        }

        @Override
        public void shutdownInput() throws IOException {
            if (Build.VERSION.SDK_INT >= AndroidVersions.API_24_ANDROID_7_0) {
                channel.shutdownInput();
            } else {
                channel.socket().shutdownInput();
            }
        }

        @Override
        public void shutdownOutput() throws IOException {
            if (Build.VERSION.SDK_INT >= AndroidVersions.API_24_ANDROID_7_0) {
                channel.shutdownOutput();
            } else {
                channel.socket().shutdownOutput();
            }
        }

        @Override
        public void close() throws IOException {
            try {
                channel.close();
            } finally {
                if (pfd != null) {
                    pfd.close();
                }
            }
        }
    }

    private static final class TcpStreamWriter implements StreamWriter {

        private final SocketChannel channel;

        TcpStreamWriter(SocketChannel channel) {
            this.channel = channel;
        }

        // The methods are synchronized because a full write may require several channel.write() calls

        @Override
        public synchronized void writeFully(ByteBuffer buffer) throws IOException {
            IO.writeFully(channel, buffer);
        }

        @Override
        public synchronized void writeFully(byte[] buffer, int offset, int len) throws IOException {
            IO.writeFully(channel, ByteBuffer.wrap(buffer, offset, len));
        }

        @Override
        public synchronized void writeFully(ByteBuffer first, ByteBuffer second) throws IOException {
            IO.writeFully(channel, first, second);
        }

        @Override
        public boolean isDirectTcp() {
            return true;
        }
    }

    private static final class ChannelInputStream extends InputStream {

        private final SocketChannel channel;

        ChannelInputStream(SocketChannel channel) {
            this.channel = channel;
        }

        @Override
        public int read() throws IOException {
            byte[] b = new byte[1];
            int r = read(b, 0, 1);
            return r == -1 ? -1 : b[0] & 0xff;
        }

        @Override
        public int read(byte[] b, int off, int len) throws IOException {
            if (len == 0) {
                return 0;
            }
            // The channel is blocking, so at least one byte is read (except on end-of-stream)
            return channel.read(ByteBuffer.wrap(b, off, len));
        }
    }

    private static final class WriterOutputStream extends OutputStream {

        private final StreamWriter writer;

        WriterOutputStream(StreamWriter writer) {
            this.writer = writer;
        }

        @Override
        public void write(int b) throws IOException {
            write(new byte[] {(byte) b}, 0, 1);
        }

        @Override
        public void write(byte[] b, int off, int len) throws IOException {
            writer.writeFully(b, off, len);
        }
    }

    /**
     * Provide the sockets connected to the client, in order.
     */
    private interface SocketSource extends Closeable {
        StreamSocket next(SocketType type) throws IOException;
    }

    /**
     * Connect to the client via "adb reverse".
     */
    private static final class ReverseSocketSource implements SocketSource {

        private final String socketName;

        ReverseSocketSource(String socketName) {
            this.socketName = socketName;
        }

        @Override
        public StreamSocket next(SocketType type) throws IOException {
            LocalSocket socket = new LocalSocket();
            try {
                socket.connect(new LocalSocketAddress(socketName));
            } catch (IOException | RuntimeException e) {
                socket.close();
                throw e;
            }
            return LocalStreamSocket.create(socket, type);
        }

        @Override
        public void close() {
            // nothing to close
        }
    }

    /**
     * Accept connections from the client, either via "adb forward" or via direct TCP.
     * <p>
     * The first accepted socket determines which one is used, the other server socket is closed immediately.
     */
    private static final class ForwardSocketSource implements SocketSource {

        private final LocalServerSocket localServer;

        // Non-null while direct TCP connections may be accepted
        private ServerSocketChannel tcpServer;
        private Selector selector;

        // Non-null once direct TCP is selected
        private InetAddress remoteAddr;

        private final Long authToken;

        ForwardSocketSource(String socketName, int directTcpPort, Long authToken) throws IOException {
            this.authToken = authToken;
            localServer = authToken == null ? new LocalServerSocket(socketName) : null;
            if (directTcpPort > 0) {
                try {
                    openTcpServer(directTcpPort);
                } catch (IOException | RuntimeException e) {
                    closeTcpServer();
                    if (authToken != null) {
                        throw e;
                    }
                    Ln.w("Could not listen on TCP port " + directTcpPort + ", direct TCP disabled: " + e.getMessage());
                }
            }
        }

        private void openTcpServer(int port) throws IOException {
            tcpServer = ServerSocketChannel.open();
            tcpServer.socket().setReuseAddress(true);
            tcpServer.socket().bind(new InetSocketAddress(port));
            tcpServer.configureBlocking(false);
            selector = Selector.open();
            tcpServer.register(selector, SelectionKey.OP_ACCEPT);
        }

        private void closeTcpServer() {
            if (tcpServer != null) {
                closeQuietly(tcpServer);
                tcpServer = null;
            }
            if (selector != null) {
                // Also deregister the channel (its file descriptor may not be released before)
                try {
                    selector.close();
                } catch (IOException e) {
                    Ln.w("Could not close selector: " + e.getMessage());
                }
                selector = null;
            }
        }

        @Override
        public StreamSocket next(SocketType type) throws IOException {
            if (authToken != null || remoteAddr != null) {
                return acceptNextTcp(type);
            }
            if (tcpServer != null) {
                return acceptFirst(type);
            }
            return LocalStreamSocket.create(localServer.accept(), type);
        }

        /**
         * Accept the first socket, from any of the two server sockets.
         */
        private StreamSocket acceptFirst(SocketType type) throws IOException {
            AtomicBoolean won = new AtomicBoolean();
            LocalAcceptor localAcceptor = new LocalAcceptor(localServer, selector, won);
            Thread localThread = new Thread(localAcceptor, "accept-local");
            localThread.setDaemon(true);
            localThread.start();

            int port = tcpServer.socket().getLocalPort();
            SocketChannel channel = null;
            try {
                channel = acceptFirstTcp(won);
            } catch (IOException | RuntimeException e) {
                Ln.w("Could not accept direct TCP connections, direct TCP disabled: " + e.getMessage());
            }

            // Either there is a winner (so the thread terminates immediately), or direct TCP failed (so wait for a local connection)
            try {
                localThread.join();
            } catch (InterruptedException e) {
                won.set(true);
                if (channel != null) {
                    closeQuietly(channel);
                }
                throw new InterruptedIOException("Interrupted while waiting for a connection");
            }

            if (channel == null) {
                closeTcpServer();
                return LocalStreamSocket.create(localAcceptor.getSocket(), type);
            }

            remoteAddr = channel.socket().getInetAddress();
            Ln.i("Direct TCP connection accepted from " + remoteAddr.getHostAddress() + " on port " + port);
            try {
                localServer.close();
            } catch (IOException e) {
                Ln.w("Could not close local server socket: " + e.getMessage());
            }
            return TcpStreamSocket.create(channel, type);
        }

        /**
         * Return the first direct TCP connection, or {@code null} if a local connection has been accepted first.
         */
        private SocketChannel acceptFirstTcp(AtomicBoolean won) throws IOException {
            while (!won.get()) {
                // Woken up immediately if a local connection is accepted
                selector.select(ACCEPT_POLL_INTERVAL_MS);
                selector.selectedKeys().clear();
                SocketChannel channel = tcpServer.accept(); // non-blocking
                if (channel != null) {
                    if (won.compareAndSet(false, true)) {
                        return channel;
                    }
                    closeQuietly(channel);
                }
            }
            return null;
        }

        private boolean authenticate(SocketChannel channel, long acceptDeadline) throws IOException {
            long deadline = Math.min(acceptDeadline, System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(AUTH_TIMEOUT_MS));
            ByteBuffer header = ByteBuffer.allocate(12);
            channel.configureBlocking(false);
            try (Selector reader = Selector.open()) {
                channel.register(reader, SelectionKey.OP_READ);
                while (header.hasRemaining()) {
                    awaitReady(reader, deadline, "direct TCP authentication");
                    if (channel.read(header) == -1) {
                        return false;
                    }
                }
            }
            header.flip();
            return header.getInt() == TCP_AUTH_MAGIC && header.getLong() == authToken;
        }

        private StreamSocket acceptNextTcp(SocketType type) throws IOException {
            long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(DIRECT_TCP_ACCEPT_TIMEOUT_MS);
            int port = tcpServer.socket().getLocalPort();
            while (true) {
                SocketChannel channel = tcpServer.accept();
                if (channel == null) {
                    awaitReady(selector, deadline, type + " direct TCP connection");
                    continue;
                }
                InetAddress addr = channel.socket().getInetAddress();
                try {
                    if ((remoteAddr == null || remoteAddr.equals(addr)) && (authToken == null || authenticate(channel, deadline))) {
                        if (remoteAddr == null) {
                            remoteAddr = addr;
                            Ln.i("Direct TCP connection accepted from " + addr.getHostAddress() + " on port " + port
                                    + (authToken != null ? " (authenticated)" : ""));
                        }
                        return TcpStreamSocket.create(channel, type);
                    }
                    Ln.w("Rejected direct TCP connection from " + addr);
                } catch (IOException e) {
                    Ln.w("Direct TCP connection failed from " + addr + ": " + e.getMessage());
                }
                closeQuietly(channel);
            }
        }

        @Override
        public void close() throws IOException {
            closeTcpServer();
            if (localServer != null) {
                localServer.close(); // no-op if already closed
            }
        }
    }

    /**
     * Wait for a connection on the local server socket, until a connection is accepted by another thread.
     */
    private static final class LocalAcceptor implements Runnable {

        private final LocalServerSocket serverSocket;
        private final Selector selector;
        private final AtomicBoolean won;

        // Written by the acceptor thread, read once it is joined
        private LocalSocket socket;
        private Exception error;

        LocalAcceptor(LocalServerSocket serverSocket, Selector selector, AtomicBoolean won) {
            this.serverSocket = serverSocket;
            this.selector = selector;
            this.won = won;
        }

        @Override
        public void run() {
            try {
                // Do not block on accept(), because closing the server socket from another thread might not wake it up
                while (!won.get()) {
                    if (poll()) {
                        LocalSocket accepted = serverSocket.accept();
                        if (won.compareAndSet(false, true)) {
                            socket = accepted;
                            selector.wakeup();
                        } else {
                            accepted.close();
                        }
                    }
                }
            } catch (IOException | ErrnoException | RuntimeException e) {
                // A direct TCP connection may still be accepted
                Ln.w("Could not accept local connections: " + e.getMessage());
                error = e;
            }
        }

        private boolean poll() throws ErrnoException {
            StructPollfd pollfd = new StructPollfd();
            pollfd.fd = serverSocket.getFileDescriptor();
            pollfd.events = (short) OsConstants.POLLIN;
            try {
                return Os.poll(new StructPollfd[] {pollfd}, ACCEPT_POLL_INTERVAL_MS) > 0;
            } catch (ErrnoException e) {
                if (e.errno == OsConstants.EINTR) {
                    return false;
                }
                throw e;
            }
        }

        LocalSocket getSocket() throws IOException {
            if (socket == null) {
                throw new IOException("Could not accept any connection", error);
            }
            return socket;
        }
    }
}
