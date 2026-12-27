#ifndef SC_UDP_AUTH_H
#define SC_UDP_AUTH_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The key is only transmitted to the device via adb, never over UDP or direct
// TCP
#define SC_UDP_AUTH_KEY_SIZE 16

// Every datagram (in both directions) ends with a tag: the first bytes of the
// HMAC-SHA256 of everything before it
#define SC_UDP_AUTH_TAG_SIZE 16

// An instance must be used from a single thread
struct sc_udp_auth {
    struct AVHMAC *hmac;
    uint8_t key[SC_UDP_AUTH_KEY_SIZE];
};

bool
sc_udp_auth_init(struct sc_udp_auth *auth,
                 const uint8_t key[static SC_UDP_AUTH_KEY_SIZE]);

void
sc_udp_auth_destroy(struct sc_udp_auth *auth);

/**
 * Append the tag to a datagram
 *
 * The buffer must have SC_UDP_AUTH_TAG_SIZE bytes available after len.
 *
 * Return the size of the whole datagram.
 */
size_t
sc_udp_auth_sign(struct sc_udp_auth *auth, uint8_t *dgram, size_t len);

/**
 * Check the tag of a datagram
 *
 * On success, *len is reduced to exclude the tag.
 */
bool
sc_udp_auth_verify(struct sc_udp_auth *auth, const uint8_t *dgram, size_t *len);

#endif
