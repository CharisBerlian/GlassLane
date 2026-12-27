#include "common.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/net.h"

#ifdef _WIN32
# include <ws2tcpip.h>
# define close_raw closesocket
#else
# include <netinet/in.h>
# include <sys/socket.h>
# include <unistd.h>
# define close_raw close
#endif

static ssize_t (*const real_net_send)(sc_socket, const void *, size_t) =
    net_send;

// Intercept the requests sent to the device
static ssize_t
test_net_send(sc_socket socket, const void *buf, size_t len);
#define net_send test_net_send

// Access the static functions
#include "../src/demuxer.c"

#define MAX_FRAMES 4096
#define MAX_EVENTS 8192
#define ONE_WAY_MS 4
#define FRAME_INTERVAL_MS 8

struct test_event {
    unsigned time_ms; // 0 if unused
    bool to_device;
    uint32_t frame_id;
    uint16_t chunk_idx;
    bool sync_request;
};

// Fake device and network
static struct {
    unsigned time_ms;
    struct test_event events[MAX_EVENTS];
    unsigned event_count;
    uint32_t frame_sizes[MAX_FRAMES];
    uint64_t frame_flags[MAX_FRAMES];
    uint32_t frame_count; // the first frame id is 1
    unsigned loss_percent;
    unsigned nacks;
    bool nack_disabled;
    // Drop this chunk on first transmission (chunk 0xFFFF for all of them)
    uint32_t drop_frame;
    uint16_t drop_chunk;

    unsigned delivered;
    int64_t last_pts;
} sim;

static uint32_t rand_state;

static const uint8_t test_key[SC_UDP_AUTH_KEY_SIZE] = "0123456789abcde";
static struct sc_udp_auth device_auth;

static bool
random_loss(void) {
    rand_state = rand_state * 1103515245 + 12345;
    return (rand_state >> 16) % 100 < sim.loss_percent;
}

static void
add_event(struct test_event event) {
    if (random_loss()) {
        return;
    }
    assert(sim.event_count < MAX_EVENTS);
    event.time_ms = sim.time_ms + ONE_WAY_MS;
    sim.events[sim.event_count++] = event;
}

static uint16_t
get_chunk_count(uint32_t frame_id) {
    return (sim.frame_sizes[frame_id] + SC_UDP_MAX_CHUNK_DATA - 1)
         / SC_UDP_MAX_CHUNK_DATA;
}

static void
device_send_frame(uint32_t size, uint64_t flags) {
    uint32_t id = ++sim.frame_count;
    assert(id < MAX_FRAMES);
    sim.frame_sizes[id] = size;
    sim.frame_flags[id] = flags;
    for (uint16_t i = 0; i < get_chunk_count(id); ++i) {
        if (id == sim.drop_frame
                && (sim.drop_chunk == i || sim.drop_chunk == 0xFFFF)) {
            continue;
        }
        add_event((struct test_event) {.frame_id = id, .chunk_idx = i});
    }
}

static ssize_t
test_net_send(sc_socket socket, const void *buf, size_t len) {
    (void) socket;
    const uint8_t *data = buf;
    assert(sc_read32be(data) == SC_UDP_NACK_MAGIC);
    bool authentic = sc_udp_auth_verify(&device_auth, buf, &len);
    assert(authentic);
    assert(len > 4 && (len - 4) % SC_UDP_NACK_ENTRY_SIZE == 0);
    ++sim.nacks;
    if (!sim.nack_disabled) {
        for (size_t i = 4; i < len; i += SC_UDP_NACK_ENTRY_SIZE) {
            add_event((struct test_event) {
                .to_device = true,
                .frame_id = sc_read32be(&data[i]),
                .chunk_idx = sc_read16be(&data[i + 4]),
            });
        }
    }
    return len + SC_UDP_AUTH_TAG_SIZE;
}

bool
sc_controller_request_sync_frame(struct sc_controller *controller) {
    (void) controller;
    add_event((struct test_event) {.to_device = true, .sync_request = true});
    return true;
}

static void
device_handle(const struct test_event *event) {
    if (event->sync_request) {
        device_send_frame(SC_PACKET_HEADER_SIZE, SC_PACKET_FLAG_SESSION);
        device_send_frame(20000, SC_PACKET_FLAG_KEY_FRAME | sim.time_ms);
        return;
    }
    assert(event->frame_id && event->frame_id <= sim.frame_count);
    uint16_t count = get_chunk_count(event->frame_id);
    for (uint16_t i = 0; i < count; ++i) {
        if (event->chunk_idx == i
                || event->chunk_idx == SC_UDP_NACK_WHOLE_FRAME) {
            add_event((struct test_event) {.frame_id = event->frame_id,
                                           .chunk_idx = i});
        }
    }
}

static uint8_t
get_content(uint32_t frame_id, size_t offset) {
    return frame_id * 31 + offset * 7 + offset / 1320;
}

static void
client_handle(struct sc_udp_receiver *receiver,
              const struct test_event *event) {
    uint32_t id = event->frame_id;
    uint32_t size = sim.frame_sizes[id];
    uint8_t dgram[SC_UDP_HEADER_SIZE + SC_UDP_MAX_CHUNK_DATA
                  + SC_UDP_AUTH_TAG_SIZE];
    sc_write32be(dgram, SC_UDP_VIDEO_MAGIC);
    sc_write32be(&dgram[4], id);
    sc_write16be(&dgram[8], event->chunk_idx);
    sc_write16be(&dgram[10], get_chunk_count(id));
    sc_write64be(&dgram[12], sim.frame_flags[id]);
    sc_write32be(&dgram[20], size);
    size_t offset = (size_t) event->chunk_idx * SC_UDP_MAX_CHUNK_DATA;
    size_t len = MIN((size_t) SC_UDP_MAX_CHUNK_DATA, size - offset);
    if (sim.frame_flags[id] & SC_PACKET_FLAG_SESSION) {
        memset(&dgram[SC_UDP_HEADER_SIZE], 0, len);
        dgram[SC_UDP_HEADER_SIZE] = 0x80;
        sc_write32be(&dgram[SC_UDP_HEADER_SIZE + 4], 1600);
        sc_write32be(&dgram[SC_UDP_HEADER_SIZE + 8], 736);
    } else {
        for (size_t i = 0; i < len; ++i) {
            dgram[SC_UDP_HEADER_SIZE + i] = get_content(id, offset + i);
        }
    }
    enum sc_sink_result result =
        sc_udp_receiver_push_datagram(receiver, dgram,
                                      sc_udp_auth_sign(&device_auth, dgram,
                                                       SC_UDP_HEADER_SIZE
                                                           + len),
                                      receiver->now);
    assert(result == SC_SINK_OK);
}

static enum sc_sink_result
sink_push(struct sc_packet_sink *sink, const AVPacket *packet) {
    (void) sink;
    // In order, without duplicates
    assert(packet->pts > sim.last_pts);
    sim.last_pts = packet->pts;
    ++sim.delivered;

    // The content must be intact
    uint8_t first = packet->data[0];
    for (int i = 0; i < packet->size; ++i) {
        assert(packet->data[i] == (uint8_t) (first + get_content(0, i)));
    }
    return SC_SINK_OK;
}

static struct sc_udp_stats
run_simulation(bool resend, unsigned duration_ms) {
    static const struct sc_packet_sink_ops ops = {
        .push = sink_push,
    };
    struct sc_packet_sink sink = {.ops = &ops};

    struct sc_demuxer demuxer = {
        .name = "test",
        .controller = (struct sc_controller *) &sink, // only tested for NULL
        .udp_resend = resend,
    };
    sc_packet_source_init(&demuxer.packet_source);
    sc_packet_source_add_sink(&demuxer.packet_source, &sink);

    struct sc_stream_session session = {
        .video = {.width = 1600, .height = 736},
    };
    AVPacket *packet = av_packet_alloc();
    assert(packet);

    struct sc_udp_receiver receiver;
    memcpy(demuxer.udp_key, test_key, sizeof(test_key));
    bool ok =
        sc_udp_receiver_init(&receiver, &demuxer, NULL, packet, &session);
    assert(ok);

    // At the end, let the network finish
    for (sim.time_ms = 1; sim.time_ms < duration_ms + 500; ++sim.time_ms) {
        receiver.now = SC_TICK_FROM_MS(sim.time_ms);

        if (sim.time_ms < duration_ms
                && sim.time_ms % FRAME_INTERVAL_MS == 1) {
            // +1 to never have the same PTS as a requested key frame
            device_send_frame(7900, sim.time_ms);
        }

        // Handling an event may add new ones, for later
        unsigned count = sim.event_count;
        unsigned remaining = 0;
        for (unsigned i = 0; i < count; ++i) {
            struct test_event event = sim.events[i];
            if (event.time_ms > sim.time_ms) {
                sim.events[remaining++] = event;
            } else if (event.to_device) {
                device_handle(&event);
            } else {
                client_handle(&receiver, &event);
            }
        }
        unsigned added = sim.event_count - count;
        memmove(&sim.events[remaining], &sim.events[count],
                added * sizeof(*sim.events));
        sim.event_count = remaining + added;

        enum sc_sink_result result =
            sc_udp_receiver_drain(&receiver, receiver.now, false);
        assert(result == SC_SINK_OK);
        sc_udp_receiver_request_missing(&receiver);
        sc_udp_receiver_request_sync(&receiver, receiver.now);
    }

    struct sc_udp_stats stats = receiver.stats;
    sc_udp_receiver_destroy(&receiver);
    av_packet_free(&packet);
    return stats;
}

static void
reset_simulation(void) {
    memset(&sim, 0, sizeof(sim));
    rand_state = 42;
}

static void test_no_loss(void) {
    for (int resend = 0; resend < 2; ++resend) {
        reset_simulation();
        struct sc_udp_stats stats = run_simulation(resend, 1000);
        assert(sim.delivered == sim.frame_count);
        assert(!sim.nacks);
        assert(stats.received == sim.frame_count * 6);
        assert(!stats.lost);
        assert(!stats.lost_frames);
        assert(!stats.freezes);
    }
}

static void test_one_chunk_lost(void) {
    // In the middle, then at the end of a frame
    static const uint16_t chunks[] = {2, 5};
    for (unsigned i = 0; i < ARRAY_LEN(chunks); ++i) {
        reset_simulation();
        sim.drop_frame = 20;
        sim.drop_chunk = chunks[i];
        struct sc_udp_stats stats = run_simulation(true, 1000);
        assert(sim.delivered == sim.frame_count);
        assert(sim.nacks == 1);
        assert(stats.lost == 1);
        assert(stats.recovered == 1);
        assert(!stats.lost_frames);
        assert(!stats.freezes);

        // Without resend, a key frame is necessary
        reset_simulation();
        sim.drop_frame = 20;
        sim.drop_chunk = chunks[i];
        stats = run_simulation(false, 1000);
        assert(sim.delivered < sim.frame_count - 1);
        assert(!sim.nacks);
        assert(stats.lost == 1);
        assert(!stats.recovered);
        assert(stats.lost_frames == 1);
        assert(stats.freezes == 1);
        assert(stats.freeze_max > 0);
    }
}

static void test_whole_frame_lost(void) {
    reset_simulation();
    sim.drop_frame = 20;
    sim.drop_chunk = 0xFFFF;
    struct sc_udp_stats stats = run_simulation(true, 1000);
    assert(sim.delivered == sim.frame_count);
    assert(stats.lost == 6);
    assert(stats.recovered == 6);
    assert(!stats.lost_frames);
    assert(!stats.freezes);
}

static void test_resend_failure(void) {
    // The device never answers: fallback to a key frame
    reset_simulation();
    sim.drop_frame = 20;
    sim.drop_chunk = 2;
    sim.nack_disabled = true;
    struct sc_udp_stats stats = run_simulation(true, 1000);
    assert(sim.nacks == SC_UDP_NACK_MAX_REQUESTS);
    assert(stats.lost == 1);
    assert(!stats.recovered);
    assert(stats.freezes == 1);
    assert(stats.freeze_max > 0);
    // The stream is recovered
    assert(sim.delivered > 100);
}

static void test_random_loss(void) {
    static const unsigned percents[] = {1, 3, 10};
    for (unsigned i = 0; i < ARRAY_LEN(percents); ++i) {
        struct sc_udp_stats stats[2];
        unsigned delivered[2];
        for (int resend = 0; resend < 2; ++resend) {
            reset_simulation();
            sim.loss_percent = percents[i];
            stats[resend] = run_simulation(resend, 20000);
            delivered[resend] = sim.delivered;
            printf("loss %u%%, resend %d: %u/%u delivered, %u freezes, %u ms\n",
                   percents[i], resend, sim.delivered, sim.frame_count,
                   (unsigned) stats[resend].freezes,
                   (unsigned) SC_TICK_TO_MS(stats[resend].freeze_total));
        }
        assert(delivered[1] > delivered[0]);
        // Do not compare the number of freezes: with many losses, the video is
        // almost always frozen without resend, so there are only a few of them
        assert(stats[1].freeze_total * 5 < stats[0].freeze_total);
        if (percents[i] <= 3) {
            assert(!stats[1].freezes);
            assert(delivered[1] == sim.frame_count);
        }
    }
}

static size_t
create_datagram(uint8_t *dgram, uint32_t frame_id, uint32_t frame_size,
                uint64_t flags) {
    sc_write32be(dgram, SC_UDP_VIDEO_MAGIC);
    sc_write32be(&dgram[4], frame_id);
    sc_write16be(&dgram[8], 0);
    sc_write16be(&dgram[10], (frame_size + SC_UDP_MAX_CHUNK_DATA - 1)
                                 / SC_UDP_MAX_CHUNK_DATA);
    sc_write64be(&dgram[12], flags);
    sc_write32be(&dgram[20], frame_size);
    size_t len = MIN(SC_UDP_MAX_CHUNK_DATA, frame_size);
    memset(&dgram[SC_UDP_HEADER_SIZE], 0, len);
    return SC_UDP_HEADER_SIZE + len;
}

static void test_forged(void) {
    struct sc_demuxer demuxer = {
        .name = "test",
        .udp_resend = true,
    };
    memcpy(demuxer.udp_key, test_key, sizeof(test_key));
    struct sc_stream_session session = {
        .video = {.width = 1600, .height = 736},
    };
    struct sc_udp_receiver receiver;
    bool ok = sc_udp_receiver_init(&receiver, &demuxer, NULL, NULL, &session);
    assert(ok);

    uint8_t dgram[SC_UDP_HEADER_SIZE + SC_UDP_MAX_CHUNK_DATA
                  + SC_UDP_AUTH_TAG_SIZE];

    // Without a valid tag, nothing must be modified or allocated
    size_t len = create_datagram(dgram, UINT32_MAX, 16000000, 0);
    memset(&dgram[len], 0, SC_UDP_AUTH_TAG_SIZE);
    for (size_t i = 0; i <= sizeof(dgram); ++i) {
        sc_udp_receiver_push_datagram(&receiver, dgram, i, 1);
    }
    assert(!receiver.max_frame_id);
    assert(!sc_udp_receiver_get_oldest(&receiver));
    assert(!receiver.slots[0].data);
    assert(!receiver.stats.received);

    // Even if it is authentic, the size is limited
    len = create_datagram(dgram, 1, SC_UDP_MAX_FRAME_SIZE + 1, 0);
    len = sc_udp_auth_sign(&device_auth, dgram, len);
    sc_udp_receiver_push_datagram(&receiver, dgram, len, 1);
    assert(!sc_udp_receiver_get_oldest(&receiver));

    // This must not loop forever at the end of the range
    receiver.awaiting_keyframe = true;
    assert(!sc_udp_receiver_is_resend_useful(&receiver, UINT32_MAX - 1));
    assert(!sc_udp_receiver_is_resend_useful(&receiver, UINT32_MAX));

    sc_udp_receiver_destroy(&receiver);
}

// Two connected UDP sockets
static sc_raw_socket
connect_sockets(sc_socket client) {
    sc_raw_socket device = socket(AF_INET, SOCK_DGRAM, 0);
    assert(device != SC_RAW_SOCKET_NONE);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(IPV4_LOCALHOST),
    };
    socklen_t addr_len = sizeof(addr);
    int r = bind(device, (struct sockaddr *) &addr, sizeof(addr));
    assert(!r);
    r = getsockname(device, (struct sockaddr *) &addr, &addr_len);
    assert(!r);
    bool ok = net_connect(client, IPV4_LOCALHOST, ntohs(addr.sin_port));
    assert(ok);

    char c = 0;
    ssize_t w = real_net_send(client, &c, 1);
    assert(w == 1);
    addr_len = sizeof(addr);
    ssize_t n = recvfrom(device, &c, 1, 0, (struct sockaddr *) &addr,
                         &addr_len);
    assert(n == 1);
    r = connect(device, (struct sockaddr *) &addr, sizeof(addr));
    assert(!r);
    return device;
}

static sc_raw_socket end_socket;

static enum sc_sink_result
sink_push_then_end(struct sc_packet_sink *sink, const AVPacket *packet) {
    (void) sink;
    (void) packet;
    ++sim.delivered;
    // Reported as end-of-stream by the main socket
    send(end_socket, "", 0, 0);
    return SC_SINK_OK;
}

static void test_invalid_datagrams_on_socket(void) {
    reset_simulation();

    // Many successive invalid datagrams must not terminate the stream
    static const struct sc_packet_sink_ops ops = {
        .push = sink_push_then_end,
    };
    struct sc_packet_sink sink = {.ops = &ops};
    struct sc_demuxer demuxer = {
        .name = "test",
        .socket = net_udp_socket(), // UDP is sufficient for this test
        .udp_socket = net_udp_socket(),
    };
    memcpy(demuxer.udp_key, test_key, sizeof(test_key));
    sc_packet_source_init(&demuxer.packet_source);
    sc_packet_source_add_sink(&demuxer.packet_source, &sink);

    // All the datagrams are sent before the first one is received
    net_set_recv_buf(demuxer.udp_socket, 1024 * 1024);

    end_socket = connect_sockets(demuxer.socket);
    sc_raw_socket device = connect_sockets(demuxer.udp_socket);

    static uint8_t garbage[5000];
    uint8_t dgram[SC_UDP_HEADER_SIZE + SC_UDP_MAX_CHUNK_DATA
                  + SC_UDP_AUTH_TAG_SIZE];
    size_t len = create_datagram(dgram, 1000, 100, 0);
    for (unsigned i = 0; i < 2 * SC_UDP_MAX_SUCCESSIVE_ERRORS; ++i) {
        send(device, (const char *) garbage, 0, 0);
    }
    for (unsigned i = 0; i < 2 * SC_UDP_MAX_SUCCESSIVE_ERRORS; ++i) {
        send(device, (const char *) garbage, sizeof(garbage), 0);
    }
    for (unsigned i = 0; i < 2 * SC_UDP_MAX_SUCCESSIVE_ERRORS; ++i) {
        send(device, (const char *) dgram, len, 0);
    }
    len = create_datagram(dgram, 1, 100, 1);
    len = sc_udp_auth_sign(&device_auth, dgram, len);
    send(device, (const char *) dgram, len, 0);

    struct sc_stream_session session = {
        .video = {.width = 1600, .height = 736},
    };
    AVPacket *packet = av_packet_alloc();
    assert(packet);
    enum sc_demuxer_status status =
        run_udp_loop(&demuxer, NULL, packet, &session);
    assert(status == SC_DEMUXER_STATUS_EOS);
    assert(sim.delivered == 1);

    av_packet_free(&packet);
    close_raw(device);
    close_raw(end_socket);
    net_close(demuxer.socket);
    net_close(demuxer.udp_socket);
}

int main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;

    bool ok = net_init() && sc_udp_auth_init(&device_auth, test_key);
    assert(ok);

    test_forged();
    test_invalid_datagrams_on_socket();
    test_no_loss();
    test_one_chunk_lost();
    test_whole_frame_lost();
    test_resend_failure();
    test_random_loss();

    sc_udp_auth_destroy(&device_auth);
    net_cleanup();
    return 0;
}
