#ifndef SC_NET_H
#define SC_NET_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef _WIN32
# include <winsock2.h>
  typedef SOCKET sc_raw_socket;
# define SC_RAW_SOCKET_NONE INVALID_SOCKET
#else // not _WIN32
  typedef int sc_raw_socket;
# define SC_RAW_SOCKET_NONE -1
#endif

#if defined(_WIN32) || defined(__APPLE__)
// On Windows and macOS, shutdown() does not interrupt accept() or read()
// calls, so net_interrupt() must call close() instead, and net_close() must
// behave accordingly.
// This causes a small race condition (once the socket is closed, its
// handle becomes invalid and may in theory be reassigned before another
// thread calls accept() or read()), but it is deemed acceptable as a
// workaround.
# define SC_SOCKET_CLOSE_ON_INTERRUPT
#endif

#ifdef SC_SOCKET_CLOSE_ON_INTERRUPT
# include <stdatomic.h>
# define SC_SOCKET_NONE NULL
  typedef struct sc_socket_wrapper {
      sc_raw_socket socket;
      atomic_flag closed;
  } *sc_socket;
#else
# define SC_SOCKET_NONE -1
  typedef sc_raw_socket sc_socket;
#endif

#define IPV4_LOCALHOST 0x7F000001

bool
net_init(void);

void
net_cleanup(void);

// Create a TCP socket
sc_socket
net_socket(void);

// Create a UDP socket
sc_socket
net_udp_socket(void);

bool
net_connect(sc_socket socket, uint32_t addr, uint16_t port);

bool
net_listen(sc_socket server_socket, uint32_t addr, uint16_t port, int backlog);

sc_socket
net_accept(sc_socket server_socket);

// the _all versions wait/retry until len bytes have been written/read
ssize_t
net_recv(sc_socket socket, void *buf, size_t len);

ssize_t
net_recv_all(sc_socket socket, void *buf, size_t len);

/**
 * Like net_recv(), but wait at most `timeout_ms` milliseconds for data
 *
 * Return 0 on timeout.
 */
ssize_t
net_recv_timeout(sc_socket socket, void *buf, size_t len, int timeout_ms);

/**
 * Wait until at least one of the two sockets is readable
 *
 * A socket is also reported as readable on end-of-stream or if it has a
 * pending error (in that case, the next call to net_recv() will not block).
 *
 * On timeout, return true with both flags set to false.
 *
 * Return false on error (typically if one of the sockets has been closed by
 * net_interrupt()).
 */
bool
net_select_read2(sc_socket s1, sc_socket s2, int timeout_ms, bool *s1_ready,
                 bool *s2_ready);

ssize_t
net_send(sc_socket socket, const void *buf, size_t len);

ssize_t
net_send_all(sc_socket socket, const void *buf, size_t len);

// Shutdown the socket (or close on Windows) so that any blocking send() or
// recv() are interrupted.
bool
net_interrupt(sc_socket socket);

// Close the socket.
// A socket must always be closed, even if net_interrupt() has been called.
bool
net_close(sc_socket socket);

// Disable Nagle's algorithm (if tcp_nodelay is true)
bool
net_set_tcp_nodelay(sc_socket socket, bool tcp_nodelay);

// Set the size of the receive buffer, in bytes (SO_RCVBUF)
bool
net_set_recv_buf(sc_socket socket, int size);

/**
 * Parse `ip` "xxx.xxx.xxx.xxx" to an IPv4 host representation
 */
bool
net_parse_ipv4(const char *ip, uint32_t *ipv4);

#endif
