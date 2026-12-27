#ifndef SC_DEMUXER_H
#define SC_DEMUXER_H

#include "common.h"

#include <stdbool.h>

#include "controller.h"
#include "trait/packet_source.h"
#include "udp_auth.h"
#include "util/net.h"
#include "util/thread.h"

struct sc_demuxer {
    struct sc_packet_source packet_source; // packet source trait

    const char *name; // must be statically allocated (e.g. a string literal)
    bool set_recv_date;

    sc_socket socket;
    sc_thread thread;

    // If set, the packets are received from this socket (the codec id and the
    // first session header are always received from the main socket)
    sc_socket udp_socket;
    // Used to request key frames on UDP packet loss, may be NULL
    struct sc_controller *controller;
    uint8_t udp_key[SC_UDP_AUTH_KEY_SIZE];
    bool udp_resend;
    bool print_udp_stats;

    const struct sc_demuxer_callbacks *cbs;
    void *cbs_userdata;
};

enum sc_demuxer_status {
    SC_DEMUXER_STATUS_EOS,
    SC_DEMUXER_STATUS_DISABLED,
    SC_DEMUXER_STATUS_ERROR,
};

struct sc_demuxer_callbacks {
    void (*on_ended)(struct sc_demuxer *demuxer, enum sc_demuxer_status,
                     void *userdata);
};

// The name must be statically allocated (e.g. a string literal)
void
sc_demuxer_init(struct sc_demuxer *demuxer, const char *name, sc_socket socket,
                bool set_recv_date,
                const struct sc_demuxer_callbacks *cbs, void *cbs_userdata);

/**
 * Receive the packets over UDP
 *
 * The UDP socket must be connected. The controller is used to request key
 * frames on packet loss, it may be NULL (if control is disabled).
 *
 * The datagrams which are not signed with the key are ignored.
 *
 * If resend is set, the missing datagrams are requested again to the device
 * before giving up (the device must support it).
 *
 * Must be called before sc_demuxer_start().
 */
void
sc_demuxer_set_udp(struct sc_demuxer *demuxer, sc_socket udp_socket,
                   const uint8_t key[static SC_UDP_AUTH_KEY_SIZE],
                   struct sc_controller *controller, bool resend,
                   bool print_stats);

bool
sc_demuxer_start(struct sc_demuxer *demuxer);

void
sc_demuxer_join(struct sc_demuxer *demuxer);

#endif
