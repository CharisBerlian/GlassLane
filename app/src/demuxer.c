#include "demuxer.h"

#include <assert.h>
#include <inttypes.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <stdlib.h>
#include <string.h>

#include "packet_merger.h"
#include "util/binary.h"
#include "util/log.h"

#define SC_PACKET_HEADER_SIZE 12

#define SC_PACKET_MAX_SIZE (64 * 1024 * 1024)

#define SC_PACKET_FLAG_SESSION   (UINT64_C(1) << 63)
#define SC_PACKET_FLAG_CONFIG    (UINT64_C(1) << 62)
#define SC_PACKET_FLAG_KEY_FRAME (UINT64_C(1) << 61)

#define SC_PACKET_PTS_MASK (SC_PACKET_FLAG_KEY_FRAME - 1)

static enum AVCodecID
sc_demuxer_to_avcodec_id(uint32_t codec_id) {
#define SC_CODEC_ID_H264 UINT32_C(0x68323634) // "h264" in ASCII
#define SC_CODEC_ID_H265 UINT32_C(0x68323635) // "h265" in ASCII
#define SC_CODEC_ID_AV1 UINT32_C(0x00617631) // "av1" in ASCII
#define SC_CODEC_ID_VP8 UINT32_C(0x00767038) // "vp8" in ASCII
#define SC_CODEC_ID_VP9 UINT32_C(0x00767039) // "vp9" in ASCII
#define SC_CODEC_ID_OPUS UINT32_C(0x6f707573) // "opus" in ASCII
#define SC_CODEC_ID_AAC UINT32_C(0x00616163) // "aac" in ASCII
#define SC_CODEC_ID_FLAC UINT32_C(0x666c6163) // "flac" in ASCII
#define SC_CODEC_ID_RAW UINT32_C(0x00726177) // "raw" in ASCII
    switch (codec_id) {
        case SC_CODEC_ID_H264:
            return AV_CODEC_ID_H264;
        case SC_CODEC_ID_H265:
            return AV_CODEC_ID_HEVC;
        case SC_CODEC_ID_AV1:
            return AV_CODEC_ID_AV1;
        case SC_CODEC_ID_VP8:
            return AV_CODEC_ID_VP8;
        case SC_CODEC_ID_VP9:
            return AV_CODEC_ID_VP9;
        case SC_CODEC_ID_OPUS:
            return AV_CODEC_ID_OPUS;
        case SC_CODEC_ID_AAC:
            return AV_CODEC_ID_AAC;
        case SC_CODEC_ID_FLAC:
            return AV_CODEC_ID_FLAC;
        case SC_CODEC_ID_RAW:
            return AV_CODEC_ID_PCM_S16LE;
        default:
            LOGE("Unknown codec id 0x%08" PRIx32, codec_id);
            return AV_CODEC_ID_NONE;
    }
}

static bool
sc_demuxer_recv_codec_id(struct sc_demuxer *demuxer, uint32_t *codec_id) {
    uint8_t data[4];
    ssize_t r = net_recv_all(demuxer->socket, data, 4);
    if (r < 4) {
        return false;
    }

    *codec_id = sc_read32be(data);
    return true;
}

static inline bool
sc_demuxer_recv_header(struct sc_demuxer *demuxer,
                       uint8_t buf[static SC_PACKET_HEADER_SIZE]) {
    // The video and audio streams contain a sequence of raw packets (as
    // provided by MediaCodec), each prefixed with a "meta" header.
    //
    // The "meta" header length is 12 bytes.
    //
    //
    // If the MSB is 1, then it is a session packet (for a video stream only),
    // which only contains a 12-byte header:
    //
    //  byte 0   byte 1   byte 2   byte 3
    // 10000000 00000000 00000000 0000000R
    // ^<------------------------------->^
    // |               padding           |
    //  `- session packet flag            `- client resized flag
    //
    //  byte 4   byte 5   byte 6   byte 7   byte 8   byte 9   byte 10  byte 11
    // ........ ........ ........ ........ ........ ........ ........ ........
    // <---------------------------------> <--------------------------------->
    //             video width                         video height
    //
    //
    // If the MSB is 0, then it is a media packet, comprised of a 12-byte header
    // followed by <packet_size> bytes containing the packet/frame:
    //
    // [. . . . . . . .|. . . .]. . . . . . . . . . . . . . . ...
    //  <-------------> <-----> <-----------------------------...
    //        PTS        packet        raw packet
    //                    size
    //  <--------------------->
    //       frame header
    //
    // The most significant bits of the PTS are used for packet flags:
    //
    //  byte 0   byte 1   byte 2   byte 3   byte 4   byte 5   byte 6   byte 7
    // 0CK..... ........ ........ ........ ........ ........ ........ ........
    // ^^^<------------------------------------------------------------------>
    // |||                                PTS
    // || `- key frame
    // | `-- config packet
    //  `--- media packet flag
    //
    //  byte 8   byte 9   byte 10  byte 11
    // ........ ........ ........ ........ ........ ........ . . .
    // <---------------------------------> <---------------- . . .
    //            packet size                       raw packet
    //
    ssize_t r = net_recv_all(demuxer->socket, buf, SC_PACKET_HEADER_SIZE);
    assert(r <= SC_PACKET_HEADER_SIZE);
    return r == SC_PACKET_HEADER_SIZE;
}

static bool
sc_demuxer_is_session(const uint8_t *header) {
    return header[0] & 0x80;
}

static void
sc_demuxer_parse_session(const uint8_t *header,
                         struct sc_stream_session *session) {
    assert(sc_demuxer_is_session(header));
    session->video.width = sc_read32be(&header[4]);
    session->video.height = sc_read32be(&header[8]);
    session->video.client_resized = header[3] & 1;
}

// Initialize the packet metadata
static bool
sc_demuxer_init_packet(struct sc_demuxer *demuxer, AVPacket *packet,
                       uint64_t pts_flags) {
    if (demuxer->set_recv_date) {
        sc_tick recv_date = sc_tick_now();

        // Store the recv date as an opaque ref
        packet->opaque_ref = av_buffer_alloc(sizeof(sc_tick));
        if (!packet->opaque_ref) {
            LOG_OOM();
            return false;
        }

        *(sc_tick *) packet->opaque_ref->data = recv_date;
    }

    if (pts_flags & SC_PACKET_FLAG_CONFIG) {
        packet->pts = AV_NOPTS_VALUE;
    } else {
        packet->pts = pts_flags & SC_PACKET_PTS_MASK;
    }

    if (pts_flags & SC_PACKET_FLAG_KEY_FRAME) {
        packet->flags |= AV_PKT_FLAG_KEY;
    }

    packet->dts = packet->pts;
    return true;
}

static bool
sc_demuxer_recv_packet(struct sc_demuxer *demuxer, const uint8_t *header,
                       AVPacket *packet) {
    assert(!sc_demuxer_is_session(header));
    uint64_t pts_flags = sc_read64be(header);
    uint32_t len = sc_read32be(&header[8]);
    if (!len) {
        LOGE("Invalid packet length: 0");
        return false;
    }

    if (len > SC_PACKET_MAX_SIZE) {
        LOGE("Invalid packet length: %" PRIu32 " (max %d)", len,
             SC_PACKET_MAX_SIZE);
        return false;
    }

    if (av_new_packet(packet, len)) {
        LOG_OOM();
        return false;
    }

    ssize_t r = net_recv_all(demuxer->socket, packet->data, len);
    if (r < 0 || ((uint32_t) r) < len) {
        av_packet_unref(packet);
        return false;
    }

    if (!sc_demuxer_init_packet(demuxer, packet, pts_flags)) {
        av_packet_unref(packet);
        return false;
    }

    return true;
}

// Each UDP datagram contains a 24-byte header, a chunk of a frame, and a tag to
// authenticate them (see udp_auth.h). The header contains:
//
//  - magic (4 bytes): "SCUV"
//  - frame id (4 bytes): 1 for the first frame, then incremented by 1 for each
//    frame (including session and config packets)
//  - chunk index (2 bytes)
//  - chunk count (2 bytes)
//  - PTS and flags (8 bytes): same as for TCP, but the session flag is
//    explicit
//  - frame size (4 bytes): the size of the whole frame
//
// All the chunks contain exactly SC_UDP_MAX_CHUNK_DATA bytes, except the last
// one.
//
// The device sends the current session and config packets (again) before every
// key frame, so any loss can be recovered by requesting a key frame.
#define SC_UDP_VIDEO_MAGIC UINT32_C(0x53435556) // "SCUV" in ASCII
#define SC_UDP_HEADER_SIZE 24
#define SC_UDP_MAX_CHUNK_DATA 1320

// Limit the memory used by the slots (the device has the same limit)
#define SC_UDP_MAX_FRAME_SIZE (16 * 1024 * 1024)

// Number of frames which may be received simultaneously. Many more are necessary
// to keep the newer frames while a missing one is requested again.
#define SC_UDP_SLOTS 4
#define SC_UDP_RESEND_SLOTS 24

// Datagram sent to the device to request missing chunks again:
//
//  - magic (4 bytes): "SCUN"
//  - for each missing chunk (at most SC_UDP_NACK_MAX_ENTRIES):
//     - frame id (4 bytes)
//     - chunk index (2 bytes), or 0xFFFF for the whole frame
//  - tag (SC_UDP_AUTH_TAG_SIZE bytes)
#define SC_UDP_NACK_MAGIC UINT32_C(0x5343554E) // "SCUN" in ASCII
#define SC_UDP_NACK_ENTRY_SIZE 6
#define SC_UDP_NACK_MAX_ENTRIES 128
#define SC_UDP_NACK_WHOLE_FRAME 0xFFFF

// Must be greater than SC_UDP_RESEND_SLOTS
#define SC_UDP_MISSING_FRAMES 32

// Tolerate datagrams slightly out-of-order before the first request
#define SC_UDP_NACK_DELAY SC_TICK_FROM_MS(2)
// If no newer chunk is received to reveal a loss at the end of a frame
#define SC_UDP_NACK_TAIL_DELAY SC_TICK_FROM_MS(10)
#define SC_UDP_NACK_RETRY_DELAY SC_TICK_FROM_MS(20)
#define SC_UDP_NACK_MAX_REQUESTS 3
// Give up on a missing frame after this delay...
#define SC_UDP_RESEND_TIMEOUT SC_TICK_FROM_MS(70)
// ...or this one if its chunks are still being received
#define SC_UDP_RESEND_MAX_TIMEOUT SC_TICK_FROM_MS(150)
#define SC_UDP_RESEND_PROGRESS_DELAY SC_TICK_FROM_MS(20)

#define SC_UDP_STATS_INTERVAL SC_TICK_FROM_SEC(10)

// If a newer frame is complete for this delay, consider that the missing one
// is lost
#define SC_UDP_REORDER_DELAY SC_TICK_FROM_MS(12)
// The same, if a newer frame has started to be received (but is not complete)
#define SC_UDP_STALL_DELAY SC_TICK_FROM_MS(25)
// If no new chunk is received for an incomplete frame during this delay,
// consider that it is lost, even if there is no newer frame
#define SC_UDP_TAIL_LOSS_DELAY SC_TICK_FROM_MS(100)

// Minimal delay between two key frame requests
#define SC_UDP_SYNC_REQUEST_DELAY SC_TICK_FROM_MS(150)

enum sc_udp_chunk_state {
    SC_UDP_CHUNK_MISSING, // must be 0
    SC_UDP_CHUNK_REQUESTED, // missing, and requested again
    SC_UDP_CHUNK_RECEIVED,
};

struct sc_udp_slot {
    bool in_use;
    bool completed;
    uint32_t frame_id;
    uint16_t chunk_count;
    uint16_t received_chunks;
    uint16_t max_chunk_idx; // the highest index received
    uint64_t pts_flags;
    uint32_t frame_size;
    sc_tick first_recv_tick;
    sc_tick last_recv_tick; // the completion date if completed

    // The buffers are kept allocated to be reused by further frames
    uint8_t *data;
    size_t data_cap;
    uint8_t *chunk_states; // enum sc_udp_chunk_state for each chunk
    size_t chunk_states_cap;
};

// A frame known to be (at least partially) missing
struct sc_udp_missing_frame {
    uint32_t frame_id; // 0 if unused
    sc_tick since;
    sc_tick last_request;
    unsigned requests;
    bool whole_requested;
};

struct sc_udp_stats {
    uint64_t received; // valid datagrams, without duplicates
    uint64_t lost; // missing datagrams (including the recovered ones)
    uint64_t recovered; // missing datagrams received after a request
    uint64_t lost_frames;
    uint64_t freezes; // number of times a key frame was necessary
    sc_tick freeze_total;
    sc_tick freeze_max;
};

struct sc_udp_receiver {
    struct sc_demuxer *demuxer;
    struct sc_udp_auth auth;
    bool forgery_reported;
    struct sc_packet_merger *merger; // NULL if config must not be merged
    AVPacket *packet;

    struct sc_udp_slot slots[SC_UDP_RESEND_SLOTS];
    unsigned slot_count; // only the first slots may be used

    // Indexed by frame_id % SC_UDP_MISSING_FRAMES
    struct sc_udp_missing_frame missing[SC_UDP_MISSING_FRAMES];
    uint32_t max_frame_id; // the highest frame id received

    sc_tick now;
    sc_tick freeze_start; // 0 if not frozen
    struct sc_udp_stats stats; // since the last print
    struct sc_udp_stats total_stats; // before the last print
    sc_tick last_stats_print;

    // All the frames up to this one have been either delivered or dropped
    uint32_t last_frame_id;

    uint32_t width;
    uint32_t height;

    // Media packets must be dropped until the next key frame
    bool awaiting_keyframe;
    // A session or config packet has been lost. Everything must be dropped
    // until the next session, because even a key frame may not be decodable.
    bool awaiting_session;

    // At least one frame has been lost just before the next expected one
    bool after_gap;

    bool has_sync_request;
    sc_tick last_sync_request;
};

static bool
sc_udp_receiver_init(struct sc_udp_receiver *receiver,
                     struct sc_demuxer *demuxer,
                     struct sc_packet_merger *merger, AVPacket *packet,
                     const struct sc_stream_session *session) {
    memset(receiver, 0, sizeof(*receiver));
    receiver->demuxer = demuxer;
    receiver->merger = merger;
    receiver->packet = packet;
    receiver->width = session->video.width;
    receiver->height = session->video.height;
    receiver->slot_count = demuxer->udp_resend ? SC_UDP_RESEND_SLOTS
                                               : SC_UDP_SLOTS;
    return sc_udp_auth_init(&receiver->auth, demuxer->udp_key);
}

static void
sc_udp_receiver_destroy(struct sc_udp_receiver *receiver) {
    sc_udp_auth_destroy(&receiver->auth);
    for (unsigned i = 0; i < SC_UDP_RESEND_SLOTS; ++i) {
        free(receiver->slots[i].data);
        free(receiver->slots[i].chunk_states);
    }
}

static bool
sc_udp_ensure_capacity(uint8_t **buf, size_t *cap, size_t size) {
    if (size <= *cap) {
        return true;
    }

    // The previous content is useless, so do not realloc()
    free(*buf);
    *cap = 0;
    *buf = malloc(size);
    if (!*buf) {
        LOG_OOM();
        return false;
    }

    *cap = size;
    return true;
}

// Return the slot in use having the smallest frame id (NULL if none)
static struct sc_udp_slot *
sc_udp_receiver_get_oldest(struct sc_udp_receiver *receiver) {
    struct sc_udp_slot *oldest = NULL;
    for (unsigned i = 0; i < receiver->slot_count; ++i) {
        struct sc_udp_slot *slot = &receiver->slots[i];
        if (slot->in_use && (!oldest || slot->frame_id < oldest->frame_id)) {
            oldest = slot;
        }
    }
    return oldest;
}

static struct sc_udp_slot *
sc_udp_receiver_find(struct sc_udp_receiver *receiver, uint32_t frame_id) {
    for (unsigned i = 0; i < receiver->slot_count; ++i) {
        struct sc_udp_slot *slot = &receiver->slots[i];
        if (slot->in_use && slot->frame_id == frame_id) {
            return slot;
        }
    }
    return NULL;
}

static struct sc_udp_slot *
sc_udp_receiver_get_free(struct sc_udp_receiver *receiver) {
    for (unsigned i = 0; i < receiver->slot_count; ++i) {
        if (!receiver->slots[i].in_use) {
            return &receiver->slots[i];
        }
    }
    return NULL;
}

// The video is frozen until the next key frame
static void
sc_udp_receiver_await_keyframe(struct sc_udp_receiver *receiver) {
    receiver->awaiting_keyframe = true;
    if (!receiver->freeze_start) {
        receiver->freeze_start = receiver->now;
        ++receiver->stats.freezes;
    }
}

static void
sc_udp_receiver_end_freeze(struct sc_udp_receiver *receiver) {
    receiver->awaiting_keyframe = false;
    if (receiver->freeze_start) {
        sc_tick duration = receiver->now - receiver->freeze_start;
        receiver->freeze_start = 0;
        receiver->stats.freeze_total += duration;
        receiver->stats.freeze_max =
            MAX(receiver->stats.freeze_max, duration);
    }
}

static void
sc_udp_stats_print(const char *title, const struct sc_udp_stats *stats) {
    uint64_t expected = stats->received + stats->lost - stats->recovered;
    double percent = expected ? 100.0 * stats->lost / expected : 0;
    LOGI("%s: %" PRIu64 " packets, %" PRIu64 " lost (%.2f%%), %" PRIu64
         " recovered; %" PRIu64 " frames lost, %" PRIu64 " freezes (max %"
         PRItick " ms, total %" PRItick " ms)", title, expected, stats->lost,
         percent, stats->recovered, stats->lost_frames, stats->freezes,
         SC_TICK_TO_MS(stats->freeze_max), SC_TICK_TO_MS(stats->freeze_total));
}

static void
sc_udp_receiver_flush_stats(struct sc_udp_receiver *receiver) {
    struct sc_udp_stats *total = &receiver->total_stats;
    const struct sc_udp_stats *stats = &receiver->stats;
    total->received += stats->received;
    total->lost += stats->lost;
    total->recovered += stats->recovered;
    total->lost_frames += stats->lost_frames;
    total->freezes += stats->freezes;
    total->freeze_total += stats->freeze_total;
    total->freeze_max = MAX(total->freeze_max, stats->freeze_max);
    memset(&receiver->stats, 0, sizeof(receiver->stats));
}

static void
sc_udp_receiver_print_stats(struct sc_udp_receiver *receiver) {
    if (!receiver->demuxer->print_udp_stats) {
        return;
    }

    if (!receiver->last_stats_print) {
        receiver->last_stats_print = receiver->now;
        return;
    }

    if (receiver->now - receiver->last_stats_print >= SC_UDP_STATS_INTERVAL) {
        sc_udp_stats_print("UDP video", &receiver->stats);
        sc_udp_receiver_flush_stats(receiver);
        receiver->last_stats_print = receiver->now;
    }
}

/**
 * Request a key frame if necessary (at a limited rate)
 *
 * It must be called regularly, to send a new request if the resulting key frame
 * is also lost.
 */
static void
sc_udp_receiver_request_sync(struct sc_udp_receiver *receiver, sc_tick now) {
    struct sc_controller *controller = receiver->demuxer->controller;
    if (!controller
            || (!receiver->awaiting_keyframe && !receiver->awaiting_session)) {
        return;
    }

    if (receiver->has_sync_request
            && now - receiver->last_sync_request < SC_UDP_SYNC_REQUEST_DELAY) {
        return;
    }

    // A key frame may be big, do not request another one while it is being
    // received
    for (unsigned i = 0; i < receiver->slot_count; ++i) {
        const struct sc_udp_slot *slot = &receiver->slots[i];
        if (slot->in_use && (slot->pts_flags & SC_PACKET_FLAG_KEY_FRAME)) {
            return;
        }
    }

    if (sc_controller_request_sync_frame(controller)) {
        receiver->has_sync_request = true;
        receiver->last_sync_request = now;
    }
}

/**
 * Give up on the next expected frame(s)
 *
 * The oldest slot is either this incomplete frame, or a newer frame if no
 * chunk at all has been received.
 */
static void
sc_udp_receiver_skip_missing(struct sc_udp_receiver *receiver,
                             struct sc_udp_slot *oldest) {
    assert(oldest->in_use);
    uint32_t gap = oldest->frame_id - receiver->last_frame_id - 1;
    if (gap) {
        LOGD("Demuxer '%s': %" PRIu32 " frame(s) lost before frame %" PRIu32,
             receiver->demuxer->name, gap, oldest->frame_id);

        receiver->last_frame_id = oldest->frame_id - 1;
        receiver->stats.lost_frames += gap;
    } else {
        assert(!oldest->completed);
        LOGD("Demuxer '%s': frame %" PRIu32 " lost (%" PRIu16 "/%" PRIu16
             " chunks received)", receiver->demuxer->name, oldest->frame_id,
             oldest->received_chunks, oldest->chunk_count);

        receiver->last_frame_id = oldest->frame_id;
        oldest->in_use = false;
        ++receiver->stats.lost_frames;
        for (unsigned i = 0; i < oldest->chunk_count; ++i) {
            // The requested chunks have already been counted
            if (oldest->chunk_states[i] == SC_UDP_CHUNK_MISSING) {
                ++receiver->stats.lost;
            }
        }
    }

    receiver->after_gap = true;
    sc_udp_receiver_await_keyframe(receiver);
}

static enum sc_sink_result
sc_udp_receiver_process_session(struct sc_udp_receiver *receiver,
                                const struct sc_udp_slot *slot) {
    if (slot->frame_size != SC_PACKET_HEADER_SIZE
            || !sc_demuxer_is_session(slot->data)) {
        LOGW("Demuxer '%s': invalid session packet ignored",
             receiver->demuxer->name);
        return SC_SINK_OK;
    }

    struct sc_stream_session session;
    sc_demuxer_parse_session(slot->data, &session);
    if (!session.video.width || !session.video.height) {
        LOGW("Demuxer '%s': invalid session video size ignored: %" PRIu32 "x%"
             PRIu32, receiver->demuxer->name, session.video.width,
             session.video.height);
        return SC_SINK_OK;
    }

    receiver->awaiting_session = false;

    if (session.video.width == receiver->width
            && session.video.height == receiver->height) {
        // Do not reopen the decoder uselessly
        return SC_SINK_OK;
    }

    receiver->width = session.video.width;
    receiver->height = session.video.height;

    return sc_packet_source_sinks_push_session(
                &receiver->demuxer->packet_source, &session);
}

/**
 * Indicate if the packets necessary to decode this frame may have been lost
 *
 * The frames are sent in this order: session, config (if any), key frame.
 */
static bool
sc_udp_receiver_is_session_missing(const struct sc_udp_receiver *receiver,
                                   const struct sc_udp_slot *slot,
                                   bool after_gap) {
    if (!after_gap) {
        return false;
    }

    if (slot->pts_flags & SC_PACKET_FLAG_CONFIG) {
        // The missing frame may be a session packet. If this config is the
        // first one or has not changed, then the size is already known.
        const struct sc_packet_merger *merger = receiver->merger;
        return merger && merger->config
            && (merger->config_size != slot->frame_size
                || memcmp(merger->config, slot->data, slot->frame_size));
    }

    return slot->pts_flags & SC_PACKET_FLAG_KEY_FRAME;
}

static enum sc_sink_result
sc_udp_receiver_process_packet(struct sc_udp_receiver *receiver,
                               const struct sc_udp_slot *slot,
                               bool after_gap) {
    struct sc_demuxer *demuxer = receiver->demuxer;
    bool is_config = slot->pts_flags & SC_PACKET_FLAG_CONFIG;
    bool is_key_frame = slot->pts_flags & SC_PACKET_FLAG_KEY_FRAME;

    if (!receiver->awaiting_session
            && sc_udp_receiver_is_session_missing(receiver, slot, after_gap)) {
        LOGD("Demuxer '%s': session or config packet lost", demuxer->name);
        receiver->awaiting_session = true;
        sc_udp_receiver_await_keyframe(receiver);
    }

    if (receiver->awaiting_session) {
        return SC_SINK_OK; // drop
    }

    if (!is_config) {
        if (receiver->merger && !receiver->merger->config) {
            // Not decodable, and it would make the decoder fail
            sc_udp_receiver_await_keyframe(receiver);
            return SC_SINK_OK; // drop
        }

        if (receiver->awaiting_keyframe) {
            if (!is_key_frame) {
                return SC_SINK_OK; // drop
            }

            LOGD("Demuxer '%s': key frame received, stream recovered",
                 demuxer->name);
            sc_udp_receiver_end_freeze(receiver);
        }
    }

    AVPacket *packet = receiver->packet;
    if (av_new_packet(packet, slot->frame_size)) {
        LOG_OOM();
        return SC_SINK_KO;
    }

    memcpy(packet->data, slot->data, slot->frame_size);

    if (!sc_demuxer_init_packet(demuxer, packet, slot->pts_flags)) {
        av_packet_unref(packet);
        return SC_SINK_KO;
    }

    if (receiver->merger
            && !sc_packet_merger_merge(receiver->merger, packet)) {
        av_packet_unref(packet);
        return SC_SINK_KO;
    }

    enum sc_sink_result result =
        sc_packet_source_sinks_push(&demuxer->packet_source, packet);
    av_packet_unref(packet);
    return result;
}

/**
 * Process the next expected frame, and release its slot
 */
static enum sc_sink_result
sc_udp_receiver_process_slot(struct sc_udp_receiver *receiver,
                             struct sc_udp_slot *slot) {
    assert(slot->in_use);
    assert(slot->completed);
    assert(slot->frame_id == receiver->last_frame_id + 1);

    bool after_gap = receiver->after_gap;
    receiver->after_gap = false;
    receiver->last_frame_id = slot->frame_id;
    slot->in_use = false; // the content is still valid

    if (slot->pts_flags & SC_PACKET_FLAG_SESSION) {
        return sc_udp_receiver_process_session(receiver, slot);
    }

    return sc_udp_receiver_process_packet(receiver, slot, after_gap);
}

/**
 * Indicate if a missing frame is worth requesting again
 *
 * Until the next key frame, only the frames necessary to decode it are useful.
 */
static bool
sc_udp_receiver_is_resend_useful(struct sc_udp_receiver *receiver,
                                 uint32_t frame_id) {
    if (!receiver->awaiting_keyframe && !receiver->awaiting_session) {
        return true;
    }

    // The frames are sent in this order: session, config, key frame
    for (unsigned i = 0; i < 3; ++i) {
        const struct sc_udp_slot *slot =
            sc_udp_receiver_find(receiver, frame_id + i);
        if (slot && (slot->pts_flags & (SC_PACKET_FLAG_SESSION
                                      | SC_PACKET_FLAG_CONFIG
                                      | SC_PACKET_FLAG_KEY_FRAME))) {
            return true;
        }
    }

    return false;
}

static struct sc_udp_missing_frame *
sc_udp_receiver_get_missing(struct sc_udp_receiver *receiver,
                            uint32_t frame_id) {
    struct sc_udp_missing_frame *missing =
        &receiver->missing[frame_id % SC_UDP_MISSING_FRAMES];
    return missing->frame_id == frame_id ? missing : NULL;
}

/**
 * Request the missing chunks again
 */
static void
sc_udp_receiver_request_missing(struct sc_udp_receiver *receiver) {
    if (!receiver->demuxer->udp_resend) {
        return;
    }

    static_assert(SC_UDP_MISSING_FRAMES > SC_UDP_RESEND_SLOTS,
                  "Two missing frames could use the same entry");

    uint8_t nack[4 + SC_UDP_NACK_MAX_ENTRIES * SC_UDP_NACK_ENTRY_SIZE
                   + SC_UDP_AUTH_TAG_SIZE];
    unsigned entries = 0;

    sc_tick now = receiver->now;
    uint32_t first_id = receiver->last_frame_id + 1;
    for (uint32_t id = first_id; id <= receiver->max_frame_id
            && id - first_id < SC_UDP_RESEND_SLOTS
            && entries < SC_UDP_NACK_MAX_ENTRIES; ++id) {
        struct sc_udp_slot *slot = sc_udp_receiver_find(receiver, id);
        // Number of chunks which should have been received
        unsigned expected_chunks = 0;
        if (slot) {
            if (slot->completed) {
                continue;
            }

            bool all = id < receiver->max_frame_id
                    || now - slot->last_recv_tick > SC_UDP_NACK_TAIL_DELAY;
            expected_chunks = all ? slot->chunk_count
                                  : slot->max_chunk_idx + 1u;
            if (slot->received_chunks >= expected_chunks) {
                // Its next chunks are expected to be received soon
                continue;
            }
        }

        struct sc_udp_missing_frame *missing =
            sc_udp_receiver_get_missing(receiver, id);
        if (!missing) {
            missing = &receiver->missing[id % SC_UDP_MISSING_FRAMES];
            missing->frame_id = id;
            missing->since = now;
            missing->last_request = 0;
            missing->requests = 0;
            missing->whole_requested = false;
        }

        if (missing->requests >= SC_UDP_NACK_MAX_REQUESTS
                || !sc_udp_receiver_is_resend_useful(receiver, id)) {
            continue;
        }

        bool ready = missing->requests
                   ? now - missing->last_request >= SC_UDP_NACK_RETRY_DELAY
                   : now - missing->since >= SC_UDP_NACK_DELAY;
        if (!ready) {
            continue;
        }

        missing->last_request = now;
        ++missing->requests;

        if (!slot) {
            missing->whole_requested = true;
            uint8_t *entry = &nack[4 + entries++ * SC_UDP_NACK_ENTRY_SIZE];
            sc_write32be(entry, id);
            sc_write16be(&entry[4], SC_UDP_NACK_WHOLE_FRAME);
            continue;
        }

        for (unsigned i = 0; i < expected_chunks
                && entries < SC_UDP_NACK_MAX_ENTRIES; ++i) {
            if (slot->chunk_states[i] == SC_UDP_CHUNK_RECEIVED) {
                continue;
            }

            if (slot->chunk_states[i] == SC_UDP_CHUNK_MISSING) {
                slot->chunk_states[i] = SC_UDP_CHUNK_REQUESTED;
                ++receiver->stats.lost;
            }

            uint8_t *entry = &nack[4 + entries++ * SC_UDP_NACK_ENTRY_SIZE];
            sc_write32be(entry, id);
            sc_write16be(&entry[4], i);
        }
    }

    if (entries) {
        sc_write32be(nack, SC_UDP_NACK_MAGIC);
        size_t len = sc_udp_auth_sign(&receiver->auth, nack,
                                      4 + entries * SC_UDP_NACK_ENTRY_SIZE);
        // Ignore errors: the request may be lost anyway, it will be repeated
        net_send(receiver->demuxer->udp_socket, nack, len);
    }
}

/**
 * Same as sc_udp_receiver_is_missing_lost(), if the missing chunks have been
 * requested again
 */
static bool
sc_udp_receiver_is_resend_expired(struct sc_udp_receiver *receiver,
                                  sc_tick now) {
    uint32_t missing_id = receiver->last_frame_id + 1;
    const struct sc_udp_missing_frame *missing =
        sc_udp_receiver_get_missing(receiver, missing_id);
    if (!missing) {
        // Still being received normally
        return false;
    }

    sc_tick elapsed = now - missing->since;
    if (elapsed <= SC_UDP_RESEND_TIMEOUT) {
        return false;
    }

    const struct sc_udp_slot *slot =
        sc_udp_receiver_find(receiver, missing_id);
    bool in_progress = slot
        && now - slot->last_recv_tick <= SC_UDP_RESEND_PROGRESS_DELAY;
    return !in_progress || elapsed > SC_UDP_RESEND_MAX_TIMEOUT;
}

/**
 * Indicate if the next expected frame must be considered lost
 *
 * The oldest slot is either this incomplete frame, or a newer frame if no
 * chunk at all has been received.
 */
static bool
sc_udp_receiver_is_missing_lost(struct sc_udp_receiver *receiver,
                                const struct sc_udp_slot *oldest,
                                sc_tick now) {
    uint32_t missing_id = receiver->last_frame_id + 1;

    if (receiver->demuxer->udp_resend
            && sc_udp_receiver_is_resend_useful(receiver, missing_id)) {
        return sc_udp_receiver_is_resend_expired(receiver, now);
    }

    for (unsigned i = 0; i < receiver->slot_count; ++i) {
        const struct sc_udp_slot *slot = &receiver->slots[i];
        if (!slot->in_use || slot->frame_id == missing_id) {
            continue;
        }

        // This frame is newer than the missing one
        assert(slot->frame_id > missing_id);

        if (slot->completed) {
            // Tolerate datagrams slightly out-of-order
            if (slot->frame_id - missing_id >= 2
                    || now - slot->last_recv_tick > SC_UDP_REORDER_DELAY) {
                return true;
            }
        } else if (now - slot->first_recv_tick > SC_UDP_STALL_DELAY) {
            return true;
        }
    }

    return oldest->frame_id == missing_id
        && now - oldest->last_recv_tick > SC_UDP_TAIL_LOSS_DELAY;
}

/**
 * Process all the frames which are ready, in order
 *
 * If need_free_slot is set, then the oldest frames are abandoned if necessary
 * until at least one slot is available.
 */
static enum sc_sink_result
sc_udp_receiver_drain(struct sc_udp_receiver *receiver, sc_tick now,
                      bool need_free_slot) {
    struct sc_udp_slot *oldest;
    while ((oldest = sc_udp_receiver_get_oldest(receiver))) {
        if (oldest->completed
                && oldest->frame_id == receiver->last_frame_id + 1) {
            enum sc_sink_result result =
                sc_udp_receiver_process_slot(receiver, oldest);
            if (result != SC_SINK_OK) {
                return result;
            }
            continue;
        }

        bool force = need_free_slot && !sc_udp_receiver_get_free(receiver);
        if (!force && !sc_udp_receiver_is_missing_lost(receiver, oldest, now)) {
            break;
        }

        sc_udp_receiver_skip_missing(receiver, oldest);
    }

    return SC_SINK_OK;
}

static enum sc_sink_result
sc_udp_receiver_push_datagram(struct sc_udp_receiver *receiver,
                              const uint8_t *dgram, size_t len, sc_tick now) {
    // Any invalid datagram is ignored

    if (!sc_udp_auth_verify(&receiver->auth, dgram, &len)) {
        if (!receiver->forgery_reported) {
            receiver->forgery_reported = true;
            LOGW("Demuxer '%s': ignoring UDP packets not sent by the device",
                 receiver->demuxer->name);
        }
        return SC_SINK_OK;
    }

    if (len <= SC_UDP_HEADER_SIZE
            || sc_read32be(dgram) != SC_UDP_VIDEO_MAGIC) {
        // In particular, additional handshake acks may be received
        return SC_SINK_OK;
    }

    uint32_t frame_id = sc_read32be(&dgram[4]);
    uint16_t chunk_idx = sc_read16be(&dgram[8]);
    uint16_t chunk_count = sc_read16be(&dgram[10]);
    uint64_t pts_flags = sc_read64be(&dgram[12]);
    uint32_t frame_size = sc_read32be(&dgram[20]);

    if (!frame_size || frame_size > SC_UDP_MAX_FRAME_SIZE
            || chunk_idx >= chunk_count) {
        return SC_SINK_OK;
    }

    uint32_t expected_chunk_count =
        (frame_size + SC_UDP_MAX_CHUNK_DATA - 1) / SC_UDP_MAX_CHUNK_DATA;
    if (chunk_count != expected_chunk_count) {
        return SC_SINK_OK;
    }

    size_t offset = (size_t) chunk_idx * SC_UDP_MAX_CHUNK_DATA;
    size_t chunk_len = MIN((size_t) SC_UDP_MAX_CHUNK_DATA, frame_size - offset);
    if (len != SC_UDP_HEADER_SIZE + chunk_len) {
        return SC_SINK_OK;
    }

    if (frame_id <= receiver->last_frame_id) {
        // Too late
        return SC_SINK_OK;
    }

    receiver->max_frame_id = MAX(receiver->max_frame_id, frame_id);

    struct sc_udp_slot *slot = sc_udp_receiver_find(receiver, frame_id);
    if (!slot) {
        slot = sc_udp_receiver_get_free(receiver);
        if (!slot) {
            if (frame_id < sc_udp_receiver_get_oldest(receiver)->frame_id) {
                // Do not abandon a newer frame for this one
                return SC_SINK_OK;
            }

            enum sc_sink_result result =
                sc_udp_receiver_drain(receiver, now, true);
            if (result != SC_SINK_OK) {
                return result;
            }

            if (frame_id <= receiver->last_frame_id) {
                // This frame has just been abandoned
                return SC_SINK_OK;
            }

            slot = sc_udp_receiver_get_free(receiver);
            assert(slot);
        }

        if (!sc_udp_ensure_capacity(&slot->data, &slot->data_cap, frame_size)
                || !sc_udp_ensure_capacity(&slot->chunk_states,
                                           &slot->chunk_states_cap,
                                           chunk_count)) {
            return SC_SINK_KO;
        }

        const struct sc_udp_missing_frame *missing =
            sc_udp_receiver_get_missing(receiver, frame_id);
        if (missing && missing->whole_requested) {
            // Now, the number of missing chunks is known
            memset(slot->chunk_states, SC_UDP_CHUNK_REQUESTED, chunk_count);
            receiver->stats.lost += chunk_count;
        } else {
            memset(slot->chunk_states, SC_UDP_CHUNK_MISSING, chunk_count);
        }
        slot->in_use = true;
        slot->completed = false;
        slot->frame_id = frame_id;
        slot->chunk_count = chunk_count;
        slot->received_chunks = 0;
        slot->max_chunk_idx = 0;
        slot->pts_flags = pts_flags;
        slot->frame_size = frame_size;
        slot->first_recv_tick = now;
    } else if (slot->chunk_count != chunk_count
            || slot->frame_size != frame_size
            || slot->pts_flags != pts_flags) {
        // Inconsistent with the other chunks
        return SC_SINK_OK;
    }

    if (slot->chunk_states[chunk_idx] == SC_UDP_CHUNK_RECEIVED) {
        // Duplicate
        return SC_SINK_OK;
    }

    ++receiver->stats.received;
    if (slot->chunk_states[chunk_idx] == SC_UDP_CHUNK_REQUESTED) {
        ++receiver->stats.recovered;
    }

    memcpy(slot->data + offset, &dgram[SC_UDP_HEADER_SIZE], chunk_len);
    slot->chunk_states[chunk_idx] = SC_UDP_CHUNK_RECEIVED;
    slot->max_chunk_idx = MAX(slot->max_chunk_idx, chunk_idx);
    slot->last_recv_tick = now;
    ++slot->received_chunks;
    if (slot->received_chunks == slot->chunk_count) {
        slot->completed = true;
    }

    return SC_SINK_OK;
}

static int
sc_udp_receiver_get_timeout_ms(struct sc_udp_receiver *receiver) {
    if (sc_udp_receiver_get_oldest(receiver)) {
        // At least one frame is pending, detect losses quickly
        return receiver->demuxer->udp_resend ? 2 : 5;
    }
    if (receiver->awaiting_keyframe || receiver->awaiting_session) {
        // Repeat the request if necessary
        return 50;
    }
    return 200;
}

static enum sc_demuxer_status
run_udp_loop(struct sc_demuxer *demuxer, struct sc_packet_merger *merger,
             AVPacket *packet, const struct sc_stream_session *session) {
    // Tolerate transient errors (e.g. a previous ICMP "port unreachable" may be
    // reported by recv())
#define SC_UDP_MAX_SUCCESSIVE_ERRORS 16
    unsigned errors = 0;

    struct sc_udp_receiver receiver;
    if (!sc_udp_receiver_init(&receiver, demuxer, merger, packet, session)) {
        return SC_DEMUXER_STATUS_ERROR;
    }

    enum sc_demuxer_status status = SC_DEMUXER_STATUS_ERROR;

    for (;;) {
        bool tcp_ready;
        bool udp_ready;
        int timeout_ms = sc_udp_receiver_get_timeout_ms(&receiver);
        bool ok = net_select_read2(demuxer->socket, demuxer->udp_socket,
                                   timeout_ms, &tcp_ready, &udp_ready);
        if (!ok) {
            // Interrupted
            status = SC_DEMUXER_STATUS_EOS;
            break;
        }

        if (tcp_ready) {
            // Nothing more is expected on the TCP socket, it is only used to
            // detect disconnection
            uint8_t tmp[64];
            if (net_recv(demuxer->socket, tmp, sizeof(tmp)) <= 0) {
                status = SC_DEMUXER_STATUS_EOS;
                break;
            }
        }

        sc_tick now = sc_tick_now();
        receiver.now = now;

        if (udp_ready) {
            // Any UDP datagram fits. On Windows, receiving a bigger one would be
            // an error, so anybody could make the stream fail.
            uint8_t dgram[65536];
            ssize_t r = net_recv(demuxer->udp_socket, dgram, sizeof(dgram));
            // For the same reason, an empty datagram is not an error (if the
            // socket is interrupted, then the TCP socket is also interrupted)
            if (r >= 0) {
                errors = 0;
                enum sc_sink_result result =
                    sc_udp_receiver_push_datagram(&receiver, dgram, r, now);
                if (result != SC_SINK_OK) {
                    break;
                }
            } else if (++errors >= SC_UDP_MAX_SUCCESSIVE_ERRORS) {
                status = SC_DEMUXER_STATUS_EOS;
                break;
            }
        }

        enum sc_sink_result result =
            sc_udp_receiver_drain(&receiver, now, false);
        if (result != SC_SINK_OK) {
            break;
        }

        sc_udp_receiver_request_missing(&receiver);
        sc_udp_receiver_request_sync(&receiver, now);
        sc_udp_receiver_print_stats(&receiver);
    }

    if (demuxer->print_udp_stats) {
        sc_udp_receiver_flush_stats(&receiver);
        sc_udp_stats_print("UDP video total", &receiver.total_stats);
    }

    sc_udp_receiver_destroy(&receiver);

    return status;
}

static int
run_demuxer(void *data) {
    struct sc_demuxer *demuxer = data;

    // Flag to report end-of-stream (i.e. device disconnected)
    enum sc_demuxer_status status = SC_DEMUXER_STATUS_ERROR;

    uint32_t raw_codec_id;
    bool ok = sc_demuxer_recv_codec_id(demuxer, &raw_codec_id);
    if (!ok) {
        LOGE("Demuxer '%s': stream disabled due to connection error",
             demuxer->name);
        goto end;
    }

    if (raw_codec_id == 0) {
        LOGW("Demuxer '%s': stream explicitly disabled by the device",
             demuxer->name);
        sc_packet_source_sinks_disable(&demuxer->packet_source);
        status = SC_DEMUXER_STATUS_DISABLED;
        goto end;
    }

    if (raw_codec_id == 1) {
        LOGE("Demuxer '%s': stream configuration error on the device",
             demuxer->name);
        goto end;
    }

    enum AVCodecID codec_id = sc_demuxer_to_avcodec_id(raw_codec_id);
    if (codec_id == AV_CODEC_ID_NONE) {
        LOGE("Demuxer '%s': stream disabled due to unsupported codec",
             demuxer->name);
        sc_packet_source_sinks_disable(&demuxer->packet_source);
        goto end;
    }

    enum AVMediaType codec_type = avcodec_get_type(codec_id);

    AVCodecParameters *params = avcodec_parameters_alloc();
    if (!params) {
        LOG_OOM();
        goto end;
    }

    params->codec_type = codec_type;
    params->codec_id = codec_id;

    uint8_t header[SC_PACKET_HEADER_SIZE];
    struct sc_stream_session session_data;

    struct sc_stream_session *session = NULL;
    if (codec_type == AVMEDIA_TYPE_VIDEO) {
        bool ok = sc_demuxer_recv_header(demuxer, header);
        if (!ok) {
            goto finally_free_params;
        }

        if (!sc_demuxer_is_session(header)) {
            LOGE("Unexpected packet (not a session header)");
            goto finally_free_params;
        }

        session = &session_data;
        sc_demuxer_parse_session(header, session);

        if (!session_data.video.width || !session_data.video.height) {
            LOGE("Invalid session video size: %" PRIu32 "x%" PRIu32,
                 session_data.video.width, session_data.video.height);
            goto finally_free_params;
        }

        params->width = session_data.video.width;
        params->height = session_data.video.height;
        params->format = AV_PIX_FMT_YUV420P;

    } else {
        // Hardcoded audio properties
        params->ch_layout = (AVChannelLayout) AV_CHANNEL_LAYOUT_STEREO;
        params->sample_rate = 48000;

        if (raw_codec_id == SC_CODEC_ID_FLAC) {
            // The sample_fmt is not set by the FLAC decoder
            params->format = AV_SAMPLE_FMT_S16;
        }
    }

    if (!sc_packet_source_sinks_open(&demuxer->packet_source, params,
                                     session)) {
        goto finally_free_params;
    }

    // Config packets must be merged with the next non-config packet only for
    // H.26x
    bool must_merge_config_packet = raw_codec_id == SC_CODEC_ID_H264
                                 || raw_codec_id == SC_CODEC_ID_H265;

    struct sc_packet_merger merger;

    if (must_merge_config_packet) {
        sc_packet_merger_init(&merger);
    }

    AVPacket *packet = av_packet_alloc();
    if (!packet) {
        LOG_OOM();
        goto finally_close_sinks;
    }

    if (demuxer->udp_socket != SC_SOCKET_NONE) {
        // Only the video stream may be received over UDP
        assert(session);
        status = run_udp_loop(demuxer,
                              must_merge_config_packet ? &merger : NULL,
                              packet, session);
        goto end_of_frames;
    }

    for (;;) {
        bool ok = sc_demuxer_recv_header(demuxer, header);
        if (!ok) {
            // end of stream
            status = SC_DEMUXER_STATUS_EOS;
            break;
        }

        if (sc_demuxer_is_session(header)) {
            sc_demuxer_parse_session(header, &session_data);
            enum sc_sink_result result =
                sc_packet_source_sinks_push_session(&demuxer->packet_source,
                                                    &session_data);
            if (result != SC_SINK_OK) {
                break;
            }
        } else {
            bool ok = sc_demuxer_recv_packet(demuxer, header, packet);
            if (!ok) {
                break;
            }

            if (must_merge_config_packet) {
                // Prepend the last config packet to every key frame
                ok = sc_packet_merger_merge(&merger, packet);
                if (!ok) {
                    av_packet_unref(packet);
                    break;
                }
            }

            enum sc_sink_result result =
                sc_packet_source_sinks_push(&demuxer->packet_source, packet);
            av_packet_unref(packet);
            if (result != SC_SINK_OK) {
                break;
            }
        }
    }

end_of_frames:
    LOGD("Demuxer '%s': end of frames", demuxer->name);

    if (must_merge_config_packet) {
        sc_packet_merger_destroy(&merger);
    }

    av_packet_free(&packet);
finally_close_sinks:
    sc_packet_source_sinks_close(&demuxer->packet_source);
finally_free_params:
    avcodec_parameters_free(&params);
end:
    demuxer->cbs->on_ended(demuxer, status, demuxer->cbs_userdata);

    return 0;
}

void
sc_demuxer_init(struct sc_demuxer *demuxer, const char *name, sc_socket socket,
                bool set_recv_date,
                const struct sc_demuxer_callbacks *cbs, void *cbs_userdata) {
    assert(socket != SC_SOCKET_NONE);

    demuxer->name = name; // statically allocated
    demuxer->socket = socket;
    demuxer->udp_socket = SC_SOCKET_NONE;
    demuxer->controller = NULL;
    demuxer->udp_resend = false;
    demuxer->print_udp_stats = false;
    sc_packet_source_init(&demuxer->packet_source);

    demuxer->set_recv_date = set_recv_date;

    assert(cbs && cbs->on_ended);

    demuxer->cbs = cbs;
    demuxer->cbs_userdata = cbs_userdata;
}

void
sc_demuxer_set_udp(struct sc_demuxer *demuxer, sc_socket udp_socket,
                   const uint8_t key[static SC_UDP_AUTH_KEY_SIZE],
                   struct sc_controller *controller, bool resend,
                   bool print_stats) {
    demuxer->udp_socket = udp_socket;
    memcpy(demuxer->udp_key, key, SC_UDP_AUTH_KEY_SIZE);
    demuxer->controller = controller;
    demuxer->udp_resend = resend;
    demuxer->print_udp_stats = print_stats;
}

bool
sc_demuxer_start(struct sc_demuxer *demuxer) {
    LOGD("Demuxer '%s': starting thread", demuxer->name);

    bool ok = sc_thread_create(&demuxer->thread, run_demuxer, "scrcpy-demuxer",
                               demuxer);
    if (!ok) {
        LOGE("Demuxer '%s': could not start thread", demuxer->name);
        return false;
    }
    return true;
}

void
sc_demuxer_join(struct sc_demuxer *demuxer) {
    sc_thread_join(&demuxer->thread, NULL);
}
