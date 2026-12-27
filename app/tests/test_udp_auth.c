#include "common.h"

#include <assert.h>
#include <string.h>

#include "udp_auth.h"
#include "util/secure_rand.h"

static void test_reference(void) {
    // The same values are tested on the device side (UdpAuthenticatorTest)
    uint8_t key[SC_UDP_AUTH_KEY_SIZE];
    for (unsigned i = 0; i < sizeof(key); ++i) {
        key[i] = i;
    }
    static const uint8_t expected[SC_UDP_AUTH_TAG_SIZE] = {
        0x48, 0xb9, 0x42, 0x8a, 0x0b, 0xbc, 0x08, 0x02,
        0x18, 0x37, 0x46, 0x9f, 0x11, 0x1b, 0x4b, 0xf6,
    };

    struct sc_udp_auth auth;
    bool ok = sc_udp_auth_init(&auth, key);
    assert(ok);

    uint8_t dgram[6 + SC_UDP_AUTH_TAG_SIZE] = "scrcpy";
    size_t len = sc_udp_auth_sign(&auth, dgram, 6);
    assert(len == sizeof(dgram));
    assert(!memcmp(dgram, "scrcpy", 6));
    assert(!memcmp(&dgram[6], expected, sizeof(expected)));

    ok = sc_udp_auth_verify(&auth, dgram, &len);
    assert(ok);
    assert(len == 6);

    // Any modified bit must be detected
    for (unsigned i = 0; i < 8 * sizeof(dgram); ++i) {
        dgram[i / 8] ^= 1 << (i % 8);
        len = sizeof(dgram);
        assert(!sc_udp_auth_verify(&auth, dgram, &len));
        assert(len == sizeof(dgram));
        dgram[i / 8] ^= 1 << (i % 8);
    }

    // Any truncation too
    for (size_t i = 0; i < sizeof(dgram); ++i) {
        len = i;
        assert(!sc_udp_auth_verify(&auth, dgram, &len));
    }

    sc_udp_auth_destroy(&auth);

    // Another key
    key[15] ^= 1;
    ok = sc_udp_auth_init(&auth, key);
    assert(ok);
    len = sizeof(dgram);
    assert(!sc_udp_auth_verify(&auth, dgram, &len));
    sc_udp_auth_destroy(&auth);
}

static void test_secure_rand(void) {
    uint8_t a[16] = {0};
    uint8_t b[16] = {0};
    uint8_t zeros[16] = {0};
    bool ok = sc_secure_rand(a, sizeof(a)) && sc_secure_rand(b, sizeof(b));
    assert(ok);
    assert(memcmp(a, b, sizeof(a)));
    assert(memcmp(a, zeros, sizeof(a)));
    assert(memcmp(b, zeros, sizeof(b)));
}

int main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;

    test_reference();
    test_secure_rand();
    return 0;
}
