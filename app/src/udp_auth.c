#include "udp_auth.h"

#include <libavutil/hmac.h>
#include <string.h>

#include "util/log.h"

#define SC_SHA256_SIZE 32

bool
sc_udp_auth_init(struct sc_udp_auth *auth,
                 const uint8_t key[static SC_UDP_AUTH_KEY_SIZE]) {
    auth->hmac = av_hmac_alloc(AV_HMAC_SHA256);
    if (!auth->hmac) {
        LOG_OOM();
        return false;
    }

    memcpy(auth->key, key, SC_UDP_AUTH_KEY_SIZE);
    return true;
}

void
sc_udp_auth_destroy(struct sc_udp_auth *auth) {
    av_hmac_free(auth->hmac);
}

static void
sc_udp_auth_compute(struct sc_udp_auth *auth, const uint8_t *data, size_t len,
                    uint8_t out[static SC_SHA256_SIZE]) {
    // It can only fail if the output buffer is too small
    av_hmac_calc(auth->hmac, data, len, auth->key, SC_UDP_AUTH_KEY_SIZE, out,
                 SC_SHA256_SIZE);
}

size_t
sc_udp_auth_sign(struct sc_udp_auth *auth, uint8_t *dgram, size_t len) {
    uint8_t digest[SC_SHA256_SIZE];
    sc_udp_auth_compute(auth, dgram, len, digest);
    memcpy(&dgram[len], digest, SC_UDP_AUTH_TAG_SIZE);
    return len + SC_UDP_AUTH_TAG_SIZE;
}

bool
sc_udp_auth_verify(struct sc_udp_auth *auth, const uint8_t *dgram,
                   size_t *len) {
    if (*len <= SC_UDP_AUTH_TAG_SIZE) {
        return false;
    }

    size_t content_len = *len - SC_UDP_AUTH_TAG_SIZE;
    uint8_t digest[SC_SHA256_SIZE];
    sc_udp_auth_compute(auth, dgram, content_len, digest);

    // Do not reveal (by the duration) how many bytes are correct
    uint8_t diff = 0;
    for (unsigned i = 0; i < SC_UDP_AUTH_TAG_SIZE; ++i) {
        diff |= digest[i] ^ dgram[content_len + i];
    }
    if (diff) {
        return false;
    }

    *len = content_len;
    return true;
}
