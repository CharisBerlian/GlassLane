#include "server.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "adb/adb.h"
#include "util/binary.h"
#include "util/env.h"
#include "util/file.h"
#include "util/log.h"
#include "util/net_intr.h"
#include "util/process.h"
#include "util/secure_rand.h"
#include "util/str.h"

#define SC_SERVER_FILENAME "scrcpy-server"

#define SC_SERVER_PATH_DEFAULT PREFIX "/share/scrcpy/" SC_SERVER_FILENAME
#define SC_DEVICE_SERVER_PATH "/data/local/tmp/scrcpy-server.jar"
#define SC_DEVICE_CACHED_SERVER_PREFIX "/data/local/tmp/scrcpy-server-"
#define SC_DEVICE_CACHED_SERVER_SUFFIX ".jar"

#define SC_ADB_PORT_DEFAULT 5555
#define SC_SOCKET_NAME_PREFIX "scrcpy_"

// Sent by the client on every direct TCP socket: magic (4) + token (8)
#define SC_DIRECT_TCP_MAGIC UINT32_C(0x53434454) // "SCDT" in ASCII
#define SC_DIRECT_TCP_AUTH_SIZE 12

// UDP handshake messages: magic (4) + token (8) + scid (4) + tag (16)
#define SC_DIRECT_UDP_HELLO_MAGIC UINT32_C(0x53435544) // "SCUD" in ASCII
#define SC_DIRECT_UDP_ACK_MAGIC UINT32_C(0x53435541) // "SCUA" in ASCII
#define SC_DIRECT_UDP_HANDSHAKE_CONTENT_SIZE 16
#define SC_DIRECT_UDP_HANDSHAKE_SIZE \
    (SC_DIRECT_UDP_HANDSHAKE_CONTENT_SIZE + SC_UDP_AUTH_TAG_SIZE)
#define SC_DIRECT_UDP_VIDEO_MAGIC UINT32_C(0x53435556) // "SCUV" in ASCII

#define SC_DIRECT_TCP_VIDEO_RECV_BUF (512 * 1024)
#define SC_DIRECT_UDP_VIDEO_RECV_BUF (1024 * 1024)

// Stop trying to connect directly to the device after this delay
#define SC_DIRECT_TCP_CONNECT_TIMEOUT SC_TICK_FROM_SEC(15)

static char *
get_server_path(void) {
    char *server_path = sc_get_env("SCRCPY_SERVER_PATH");
    if (server_path) {
        // if the envvar is set, use it
        LOGD("Using SCRCPY_SERVER_PATH: %s", server_path);
        return server_path;
    }

#ifndef PORTABLE
    LOGD("Using server: " SC_SERVER_PATH_DEFAULT);
    server_path = strdup(SC_SERVER_PATH_DEFAULT);
    if (!server_path) {
        LOG_OOM();
        return NULL;
    }
#else
    server_path = sc_file_get_local_path(SC_SERVER_FILENAME);
    if (!server_path) {
        LOGE("Could not get local file path, "
             "using " SC_SERVER_FILENAME " from current directory");
        return strdup(SC_SERVER_FILENAME);
    }

    LOGD("Using server (portable): %s", server_path);
#endif

    return server_path;
}

static FILE *
open_binary_file(const char *path) {
#ifdef _WIN32
    wchar_t *wide_path = sc_str_to_wchars(path);
    if (!wide_path) {
        LOG_OOM();
        return NULL;
    }

    FILE *file = _wfopen(wide_path, L"rb");
    free(wide_path);
    return file;
#else
    return fopen(path, "rb");
#endif
}

/**
 * Compute the 64-bit FNV-1a hash and the size of a local file
 */
static bool
hash_file(const char *path, uint64_t *out_hash, uint64_t *out_size) {
    FILE *file = open_binary_file(path);
    if (!file) {
        LOGW("Could not open '%s'", path);
        return false;
    }

    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    uint64_t size = 0;

    uint8_t buf[4096];
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), file)) > 0) {
        for (size_t i = 0; i < r; ++i) {
            hash ^= buf[i];
            hash *= UINT64_C(0x100000001b3);
        }
        size += r;
    }

    bool ok = !ferror(file);
    fclose(file);

    if (!ok) {
        LOGW("Could not read '%s'", path);
        return false;
    }

    *out_hash = hash;
    *out_size = size;
    return true;
}

/**
 * Make the server available on the device at a path which depends on its
 * content, so that it is pushed only once.
 *
 * On success, initialize server->device_server_path and
 * server->use_cached_server.
 */
static bool
push_cached_server(struct sc_server *server, const char *local_path) {
    struct sc_intr *intr = &server->intr;
    const char *serial = server->serial;

    uint64_t hash;
    uint64_t size;
    if (!hash_file(local_path, &hash, &size)) {
        return false;
    }

    char *remote_path;
    int r = asprintf(&remote_path,
                     SC_DEVICE_CACHED_SERVER_PREFIX "%08" PRIx32 "%08" PRIx32
                     SC_DEVICE_CACHED_SERVER_SUFFIX,
                     (uint32_t) (hash >> 32), (uint32_t) hash);
    if (r == -1) {
        LOG_OOM();
        return false;
    }

    // Also compare the size, to detect a previous push which was interrupted
    uint64_t remote_size;
    bool ok = sc_adb_get_file_size(intr, serial, remote_path, &remote_size,
                                   SC_ADB_SILENT);
    if (ok && remote_size == size) {
        LOGI("Using cached server: %s", remote_path);
    } else {
        // Remove the old versions (best effort)
        sc_adb_remove(intr, serial,
                      SC_DEVICE_CACHED_SERVER_PREFIX "*"
                      SC_DEVICE_CACHED_SERVER_SUFFIX, SC_ADB_SILENT);

        ok = sc_adb_push(intr, serial, local_path, remote_path, 0);
        if (!ok) {
            free(remote_path);
            return false;
        }
    }

    server->device_server_path = remote_path;
    server->use_cached_server = true;
    return true;
}

static bool
push_server(struct sc_server *server) {
    char *server_path = get_server_path();
    if (!server_path) {
        return false;
    }
    if (!sc_file_is_regular(server_path)) {
        LOGE("'%s' does not exist or is not a regular file\n", server_path);
        free(server_path);
        return false;
    }

    bool ok = push_cached_server(server, server_path);
    if (!ok && !sc_intr_is_interrupted(&server->intr)) {
        LOGW("Could not use a cached server, pushing it to the default path");
        ok = sc_adb_push(&server->intr, server->serial, server_path,
                         SC_DEVICE_SERVER_PATH, 0);
    }

    free(server_path);
    return ok;
}

static const char *
log_level_to_server_string(enum sc_log_level level) {
    switch (level) {
        case SC_LOG_LEVEL_VERBOSE:
            return "verbose";
        case SC_LOG_LEVEL_DEBUG:
            return "debug";
        case SC_LOG_LEVEL_INFO:
            return "info";
        case SC_LOG_LEVEL_WARN:
            return "warn";
        case SC_LOG_LEVEL_ERROR:
            return "error";
        default:
            assert(!"unexpected log level");
            return NULL;
    }
}

static bool
sc_server_sleep(struct sc_server *server, sc_tick deadline) {
    sc_mutex_lock(&server->mutex);
    bool timed_out = false;
    while (!server->stopped && !timed_out) {
        timed_out = !sc_cond_timedwait(&server->cond_stopped,
                                       &server->mutex, deadline);
    }
    bool stopped = server->stopped;
    sc_mutex_unlock(&server->mutex);

    return !stopped;
}

static const char *
sc_server_get_codec_name(enum sc_codec codec) {
    switch (codec) {
        case SC_CODEC_H264:
            return "h264";
        case SC_CODEC_H265:
            return "h265";
        case SC_CODEC_AV1:
            return "av1";
        case SC_CODEC_VP8:
            return "vp8";
        case SC_CODEC_VP9:
            return "vp9";
        case SC_CODEC_OPUS:
            return "opus";
        case SC_CODEC_AAC:
            return "aac";
        case SC_CODEC_FLAC:
            return "flac";
        case SC_CODEC_RAW:
            return "raw";
        default:
            assert(!"unexpected codec");
            return NULL;
    }
}

static const char *
sc_server_get_camera_facing_name(enum sc_camera_facing camera_facing) {
    switch (camera_facing) {
        case SC_CAMERA_FACING_FRONT:
            return "front";
        case SC_CAMERA_FACING_BACK:
            return "back";
        case SC_CAMERA_FACING_EXTERNAL:
            return "external";
        default:
            assert(!"unexpected camera facing");
            return NULL;
    }
}

static const char *
sc_server_get_audio_source_name(enum sc_audio_source audio_source) {
    switch (audio_source) {
        case SC_AUDIO_SOURCE_OUTPUT:
            return "output";
        case SC_AUDIO_SOURCE_MIC:
            return "mic";
        case SC_AUDIO_SOURCE_PLAYBACK:
            return "playback";
        case SC_AUDIO_SOURCE_MIC_UNPROCESSED:
            return "mic-unprocessed";
        case SC_AUDIO_SOURCE_MIC_CAMCORDER:
            return "mic-camcorder";
        case SC_AUDIO_SOURCE_MIC_VOICE_RECOGNITION:
            return "mic-voice-recognition";
        case SC_AUDIO_SOURCE_MIC_VOICE_COMMUNICATION:
            return "mic-voice-communication";
        case SC_AUDIO_SOURCE_VOICE_CALL:
            return "voice-call";
        case SC_AUDIO_SOURCE_VOICE_CALL_UPLINK:
            return "voice-call-uplink";
        case SC_AUDIO_SOURCE_VOICE_CALL_DOWNLINK:
            return "voice-call-downlink";
        case SC_AUDIO_SOURCE_VOICE_PERFORMANCE:
            return "voice-performance";
        default:
            assert(!"unexpected audio source");
            return NULL;
    }
}

static const char *
sc_server_get_display_ime_policy_name(enum sc_display_ime_policy policy) {
    switch (policy) {
        case SC_DISPLAY_IME_POLICY_LOCAL:
            return "local";
        case SC_DISPLAY_IME_POLICY_FALLBACK:
            return "fallback";
        case SC_DISPLAY_IME_POLICY_HIDE:
            return "hide";
        default:
            assert(!"unexpected display IME policy");
            return NULL;
    }
}

static bool
validate_string(const char *s) {
    // The parameters values are passed as command line arguments to adb, so
    // they must either be properly escaped, or they must not contain any
    // special shell characters.
    // Since they are not properly escaped on Windows anyway (see
    // sys/win/process.c), just forbid special shell characters.
    if (strpbrk(s, " ;'\"*$?&`#\\|<>[]{}()!~\r\n")) {
        LOGE("Invalid server param: [%s]", s);
        return false;
    }

    return true;
}

static sc_pid
execute_server(struct sc_server *server,
               const struct sc_server_params *params) {
    sc_pid pid = SC_PROCESS_NONE;

    const char *serial = server->serial;
    assert(serial);

    char *classpath;
    int r = asprintf(&classpath, "CLASSPATH=%s",
                     server->device_server_path ? server->device_server_path
                                                : SC_DEVICE_SERVER_PATH);
    if (r == -1) {
        LOG_OOM();
        return SC_PROCESS_NONE;
    }

    const char *cmd[128];
    unsigned count = 0;
    cmd[count++] = sc_adb_get_executable();
    cmd[count++] = "-s";
    cmd[count++] = serial;
    cmd[count++] = "shell";
    cmd[count++] = classpath;
    cmd[count++] = "app_process";

#ifdef SERVER_DEBUGGER
    uint16_t sdk_version = sc_adb_get_device_sdk_version(&server->intr, serial);
    if (!sdk_version) {
        LOGE("Could not determine SDK version");
        free(classpath);
        return SC_PROCESS_NONE;
    }

# define SERVER_DEBUGGER_PORT "5005"
    const char *dbg;
    if (sdk_version < 28) {
        // Android < 9
        dbg = "-agentlib:jdwp=transport=dt_socket,suspend=y,server=y,address="
              SERVER_DEBUGGER_PORT;
    } else if (sdk_version < 30) {
        // Android >= 9 && Android < 11
        dbg = "-XjdwpProvider:internal -XjdwpOptions:transport=dt_socket,"
              "suspend=y,server=y,address=" SERVER_DEBUGGER_PORT;
    } else {
        // Android >= 11
        // Contrary to the other methods, this does not suspend on start.
        // <https://github.com/Genymobile/scrcpy/pull/5466>
        dbg = "-XjdwpProvider:adbconnection";
    }
    cmd[count++] = dbg;
#endif

    cmd[count++] = "/"; // unused
    cmd[count++] = "com.genymobile.scrcpy.Server";
    cmd[count++] = SCRCPY_VERSION;

    unsigned dyn_idx = count; // from there, the strings are allocated
#define ADD_PARAM(fmt, ...) do { \
        char *p; \
        if (asprintf(&p, fmt, ## __VA_ARGS__) == -1) { \
            goto end; \
        } \
        cmd[count++] = p; \
    } while(0)
#define VALIDATE_STRING(s) do { \
        if (!validate_string(s)) { \
            goto end; \
        } \
    } while(0)

    ADD_PARAM("scid=%08x", params->scid);
    ADD_PARAM("log_level=%s", log_level_to_server_string(params->log_level));

    if (!params->video) {
        ADD_PARAM("video=false");
    }
    if (params->video_bit_rate) {
        ADD_PARAM("video_bit_rate=%" PRIu32, params->video_bit_rate);
    }
    if (params->limit_video_bit_rate) {
        ADD_PARAM("limit_video_bit_rate=true");
    }
    if (!params->audio) {
        ADD_PARAM("audio=false");
    }
    if (params->audio_bit_rate) {
        ADD_PARAM("audio_bit_rate=%" PRIu32, params->audio_bit_rate);
    }
    if (params->video_codec != SC_CODEC_H264) {
        ADD_PARAM("video_codec=%s",
                  sc_server_get_codec_name(params->video_codec));
    }
    if (params->audio_codec != SC_CODEC_OPUS) {
        ADD_PARAM("audio_codec=%s",
            sc_server_get_codec_name(params->audio_codec));
    }
    if (params->video_source != SC_VIDEO_SOURCE_DISPLAY) {
        assert(params->video_source == SC_VIDEO_SOURCE_CAMERA);
        ADD_PARAM("video_source=camera");
    }
    // If audio is enabled, an "auto" audio source must have been resolved
    assert(params->audio_source != SC_AUDIO_SOURCE_AUTO || !params->audio);
    if (params->audio_source != SC_AUDIO_SOURCE_OUTPUT && params->audio) {
        ADD_PARAM("audio_source=%s",
                  sc_server_get_audio_source_name(params->audio_source));
    }
    if (params->audio_dup) {
        ADD_PARAM("audio_dup=true");
    }
    if (params->max_size) {
        ADD_PARAM("max_size=%" PRIu16, params->max_size);
    }
    if (params->max_fps) {
        VALIDATE_STRING(params->max_fps);
        ADD_PARAM("max_fps=%s", params->max_fps);
    }
    if (params->min_size_alignment != 1) {
        ADD_PARAM("min_size_alignment=%" PRIu8, params->min_size_alignment);
    }
    if (params->angle) {
        VALIDATE_STRING(params->angle);
        ADD_PARAM("angle=%s", params->angle);
    }
    if (params->capture_orientation_lock != SC_ORIENTATION_UNLOCKED
            || params->capture_orientation != SC_ORIENTATION_0) {
        if (params->capture_orientation_lock == SC_ORIENTATION_LOCKED_INITIAL) {
            ADD_PARAM("capture_orientation=@");
        } else {
            const char *orient =
                sc_orientation_get_name(params->capture_orientation);
            bool locked =
                params->capture_orientation_lock != SC_ORIENTATION_UNLOCKED;
            ADD_PARAM("capture_orientation=%s%s", locked ? "@" : "", orient);
        }
    }
    // With --list-*, the server does not open any connection
    bool direct = params->direct_tcp && !params->list;
    if (server->tunnel.forward || direct) {
        ADD_PARAM("tunnel_forward=true");
    }
    if (direct) {
        assert(server->direct_port);
        assert(server->direct_auth_token);
        ADD_PARAM("direct_tcp_port=%" PRIu16, server->direct_port);
        ADD_PARAM("direct_auth_token=%08" PRIx32 "%08" PRIx32,
                  (uint32_t) (server->direct_auth_token >> 32),
                  (uint32_t) server->direct_auth_token);
        if (params->direct_udp && params->video) {
            ADD_PARAM("direct_udp=true");
            char key[2 * SC_UDP_AUTH_KEY_SIZE + 1];
            for (unsigned i = 0; i < SC_UDP_AUTH_KEY_SIZE; ++i) {
                snprintf(&key[2 * i], 3, "%02x", server->direct_udp_key[i]);
            }
            ADD_PARAM("direct_udp_key=%s", key);
            if (params->direct_udp_priority != SC_DIRECT_UDP_PRIORITY_HIGH) {
                bool low =
                    params->direct_udp_priority == SC_DIRECT_UDP_PRIORITY_LOW;
                ADD_PARAM("direct_udp_priority=%s", low ? "low" : "normal");
            }
            if (params->direct_udp_resend) {
                ADD_PARAM("direct_udp_resend=true");
            }
        }
    }
    if (server->use_cached_server) {
        // The server must not delete itself
        ADD_PARAM("unlink_self=false");
    }
    if (params->crop) {
        VALIDATE_STRING(params->crop);
        ADD_PARAM("crop=%s", params->crop);
    }
    if (!params->control) {
        // By default, control is true
        ADD_PARAM("control=false");
    }
    if (params->display_id) {
        ADD_PARAM("display_id=%" PRIu32, params->display_id);
    }
    if (params->camera_id) {
        VALIDATE_STRING(params->camera_id);
        ADD_PARAM("camera_id=%s", params->camera_id);
    }
    if (params->camera_size) {
        VALIDATE_STRING(params->camera_size);
        ADD_PARAM("camera_size=%s", params->camera_size);
    }
    if (params->camera_facing != SC_CAMERA_FACING_ANY) {
        ADD_PARAM("camera_facing=%s",
            sc_server_get_camera_facing_name(params->camera_facing));
    }
    if (params->camera_ar) {
        VALIDATE_STRING(params->camera_ar);
        ADD_PARAM("camera_ar=%s", params->camera_ar);
    }
    if (params->camera_fps) {
        ADD_PARAM("camera_fps=%" PRIu16, params->camera_fps);
    }
    if (params->camera_high_speed) {
        ADD_PARAM("camera_high_speed=true");
    }
    if (params->camera_torch) {
        ADD_PARAM("camera_torch=true");
    }
    if (params->camera_zoom) {
        VALIDATE_STRING(params->camera_zoom);
        ADD_PARAM("camera_zoom=%s", params->camera_zoom);
    }
    if (params->show_touches) {
        ADD_PARAM("show_touches=true");
    }
    if (params->stay_awake) {
        ADD_PARAM("stay_awake=true");
    }
    if (params->screen_off_timeout != -1) {
        assert(params->screen_off_timeout >= 0);
        uint64_t ms = SC_TICK_TO_MS(params->screen_off_timeout);
        ADD_PARAM("screen_off_timeout=%" PRIu64, ms);
    }
    if (params->video_codec_options) {
        VALIDATE_STRING(params->video_codec_options);
        ADD_PARAM("video_codec_options=%s", params->video_codec_options);
    }
    if (params->audio_codec_options) {
        VALIDATE_STRING(params->audio_codec_options);
        ADD_PARAM("audio_codec_options=%s", params->audio_codec_options);
    }
    if (params->video_encoder) {
        VALIDATE_STRING(params->video_encoder);
        ADD_PARAM("video_encoder=%s", params->video_encoder);
    }
    if (params->audio_encoder) {
        VALIDATE_STRING(params->audio_encoder);
        ADD_PARAM("audio_encoder=%s", params->audio_encoder);
    }
    if (params->power_off_on_close) {
        ADD_PARAM("power_off_on_close=true");
    }
    if (!params->clipboard_autosync) {
        // By default, clipboard_autosync is true
        ADD_PARAM("clipboard_autosync=false");
    }
    if (!params->downsize_on_error) {
        // By default, downsize_on_error is true
        ADD_PARAM("downsize_on_error=false");
    }
    if (!params->cleanup) {
        // By default, cleanup is true
        ADD_PARAM("cleanup=false");
    }
    if (!params->power_on) {
        // By default, power_on is true
        ADD_PARAM("power_on=false");
    }
    if (params->new_display) {
        VALIDATE_STRING(params->new_display);
        ADD_PARAM("new_display=%s", params->new_display);
    }
    if (params->flex_display) {
        ADD_PARAM("flex_display=true");
    }
    if (params->ignore_video_encoder_constraints) {
        ADD_PARAM("ignore_video_encoder_constraints=true");
    }
    if (params->display_ime_policy != SC_DISPLAY_IME_POLICY_UNDEFINED) {
        ADD_PARAM("display_ime_policy=%s",
            sc_server_get_display_ime_policy_name(params->display_ime_policy));
    }
    if (!params->vd_destroy_content) {
        ADD_PARAM("vd_destroy_content=false");
    }
    if (!params->vd_system_decorations) {
        ADD_PARAM("vd_system_decorations=false");
    }
    if (params->vd_desktop_mode) {
        ADD_PARAM("vd_desktop_mode=true");
    }
    if (params->vd_name) {
        VALIDATE_STRING(params->vd_name);
        ADD_PARAM("vd_name=%s", params->vd_name);
    }
    if (params->keep_active) {
        ADD_PARAM("keep_active=true");
    }
    if (params->list & SC_OPTION_LIST_ENCODERS) {
        ADD_PARAM("list_encoders=true");
    }
    if (params->list & SC_OPTION_LIST_DISPLAYS) {
        ADD_PARAM("list_displays=true");
    }
    if (params->list & SC_OPTION_LIST_CAMERAS) {
        ADD_PARAM("list_cameras=true");
    }
    if (params->list & SC_OPTION_LIST_CAMERA_SIZES) {
        ADD_PARAM("list_camera_sizes=true");
    }
    if (params->list & SC_OPTION_LIST_APPS) {
        ADD_PARAM("list_apps=true");
    }

#undef ADD_PARAM

    cmd[count++] = NULL;

#ifdef SERVER_DEBUGGER
    LOGI("Server debugger listening%s...",
         sdk_version < 30 ? " on port " SERVER_DEBUGGER_PORT : "");
    // For Android < 11, from the computer:
    //     - run `adb forward tcp:5005 tcp:5005`
    // For Android >= 11:
    //     - execute `adb jdwp` to get the jdwp port
    //     - run `adb forward tcp:5005 jdwp:XXXX` (replace XXXX)
    //
    // Then, from Android Studio: Run > Debug > Edit configurations...
    // On the left, click on '+', "Remote", with:
    //     Host: localhost
    //     Port: 5005
    // Then click on "Debug"
#endif
    // Inherit both stdout and stderr (all server logs are printed to stdout)
    pid = sc_adb_execute(cmd, 0);

end:
    for (unsigned i = dyn_idx; i < count; ++i) {
        free((char *) cmd[i]);
    }
    free(classpath);

    return pid;
}

static bool
connect_socket(struct sc_server *server, sc_socket socket, uint32_t host,
               uint16_t port) {
    struct sc_intr *intr = &server->intr;

    bool ok = net_connect_intr(intr, socket, host, port);
    if (!ok) {
        return false;
    }

    if (server->params.direct_tcp) {
        // The port is exposed on the network, so the client must authenticate
        uint8_t auth[SC_DIRECT_TCP_AUTH_SIZE];
        sc_write32be(auth, SC_DIRECT_TCP_MAGIC);
        sc_write64be(&auth[4], server->direct_auth_token);

        ssize_t w = net_send_all_intr(intr, socket, auth, sizeof(auth));
        if (w != (ssize_t) sizeof(auth)) {
            return false;
        }
    }

    return true;
}

static bool
connect_and_read_byte(struct sc_server *server, sc_socket socket,
                      uint32_t tunnel_host, uint16_t tunnel_port) {
    bool ok = connect_socket(server, socket, tunnel_host, tunnel_port);
    if (!ok) {
        return false;
    }

    char byte;
    // the connection may succeed even if the server behind the "adb tunnel"
    // is not listening, so read one byte to detect a working connection
    // (for a direct connection, it confirms that the client is authenticated)
    if (net_recv_intr(&server->intr, socket, &byte, 1) != 1) {
        // the server is not listening yet behind the adb tunnel
        return false;
    }

    return true;
}

static sc_socket
connect_to_server(struct sc_server *server, unsigned attempts, sc_tick delay,
                  uint32_t host, uint16_t port) {
    bool direct = server->params.direct_tcp;
    // Contrary to an adb tunnel, a direct connection attempt may block for a
    // long time if the device is not reachable, so also limit the duration
    sc_tick direct_deadline = sc_tick_now() + SC_DIRECT_TCP_CONNECT_TIMEOUT;

    do {
        LOGD("Remaining connection attempts: %u", attempts);
        sc_socket socket = net_socket();
        if (socket != SC_SOCKET_NONE) {
            if (direct && server->params.video) {
                // The first socket is the video socket. The buffer size must
                // be set before connecting to impact the TCP window scaling.
                net_set_recv_buf(socket, SC_DIRECT_TCP_VIDEO_RECV_BUF);
            }

            bool ok = connect_and_read_byte(server, socket, host, port);
            if (ok) {
                // it worked!
                return socket;
            }

            net_close(socket);
        }

        if (sc_intr_is_interrupted(&server->intr)) {
            // Stop immediately
            break;
        }

        if (direct && sc_tick_now() >= direct_deadline) {
            break;
        }

        if (attempts) {
            sc_tick deadline = sc_tick_now() + delay;
            bool ok = sc_server_sleep(server, deadline);
            if (!ok) {
                LOGI("Connection attempt stopped");
                break;
            }
        }
    } while (--attempts);
    return SC_SOCKET_NONE;
}

bool
sc_server_init(struct sc_server *server, const struct sc_server_params *params,
              const struct sc_server_callbacks *cbs, void *cbs_userdata) {
    // The allocated data in params (const char *) must remain valid until the
    // end of the program
    server->params = *params;

    bool ok = sc_adb_init();
    if (!ok) {
        return false;
    }

    ok = sc_mutex_init(&server->mutex);
    if (!ok) {
        sc_adb_destroy();
        return false;
    }

    ok = sc_cond_init(&server->cond_stopped);
    if (!ok) {
        sc_mutex_destroy(&server->mutex);
        sc_adb_destroy();
        return false;
    }

    ok = sc_intr_init(&server->intr);
    if (!ok) {
        sc_cond_destroy(&server->cond_stopped);
        sc_mutex_destroy(&server->mutex);
        sc_adb_destroy();
        return false;
    }

    server->serial = NULL;
    server->device_socket_name = NULL;
    server->device_server_path = NULL;
    server->use_cached_server = false;
    server->direct_host = 0;
    server->direct_port = 0;
    server->direct_auth_token = 0;
    server->stopped = false;

    if (server->params.direct_udp) {
        // Only the video stream is transmitted over UDP
        server->params.direct_tcp = true;
    }

    server->video_socket = SC_SOCKET_NONE;
    server->audio_socket = SC_SOCKET_NONE;
    server->control_socket = SC_SOCKET_NONE;
    server->video_udp_socket = SC_SOCKET_NONE;

    sc_adb_tunnel_init(&server->tunnel);

    assert(cbs);
    assert(cbs->on_connection_failed);
    assert(cbs->on_connected);
    assert(cbs->on_disconnected);

    server->cbs = cbs;
    server->cbs_userdata = cbs_userdata;

    return true;
}

static bool
device_read_info(struct sc_intr *intr, sc_socket device_socket,
                 struct sc_server_info *info) {
    uint8_t buf[SC_DEVICE_NAME_FIELD_LENGTH];
    ssize_t r = net_recv_all_intr(intr, device_socket, buf, sizeof(buf));
    if (r < SC_DEVICE_NAME_FIELD_LENGTH) {
        LOGE("Could not retrieve device information");
        return false;
    }
    // in case the client sends garbage
    buf[SC_DEVICE_NAME_FIELD_LENGTH - 1] = '\0';
    static_assert(sizeof(info->device_name) == SC_DEVICE_NAME_FIELD_LENGTH);
    memcpy(info->device_name, buf, SC_DEVICE_NAME_FIELD_LENGTH);

    return true;
}

/**
 * Determine the address, the port and the secrets for a direct connection
 */
static bool
sc_server_init_direct(struct sc_server *server) {
    const struct sc_server_params *params = &server->params;
    const char *serial = server->serial;
    assert(serial);

    if (params->tunnel_host) {
        server->direct_host = params->tunnel_host;
    } else {
        // For a device connected via TCP/IP, the serial is "a.b.c.d:port"
        size_t len = strspn(serial, "0123456789.");
        char *ip;
        if (len && serial[len] == ':') {
            ip = strdup(serial);
            if (!ip) {
                LOG_OOM();
                return false;
            }
            ip[len] = '\0';
        } else {
            ip = sc_adb_get_device_ip(&server->intr, serial, 0);
            if (!ip) {
                LOGE("Device IP not found, specify it with --tunnel-host=");
                return false;
            }
        }

        bool ok = net_parse_ipv4(ip, &server->direct_host);
        free(ip);
        if (!ok) {
            // error already logged
            return false;
        }
    }

    server->direct_port = params->tunnel_port ? params->tunnel_port
                                              : params->port_range.first;
    if (!server->direct_port) {
        server->direct_port = DEFAULT_LOCAL_PORT_RANGE_FIRST;
    }

    do {
        if (!sc_secure_rand(&server->direct_auth_token,
                            sizeof(server->direct_auth_token))) {
            return false;
        }
    } while (!server->direct_auth_token);

    return sc_secure_rand(server->direct_udp_key,
                          sizeof(server->direct_udp_key));
}

/**
 * Open a UDP socket to receive the video stream
 *
 * The client sends the first datagrams, so that the server knows its address,
 * and any firewall between them accepts the datagrams sent by the server.
 */
static sc_socket
sc_server_connect_udp(struct sc_server *server) {
    struct sc_udp_auth auth;
    if (!sc_udp_auth_init(&auth, server->direct_udp_key)) {
        return SC_SOCKET_NONE;
    }

    sc_socket socket = net_udp_socket();
    if (socket == SC_SOCKET_NONE) {
        sc_udp_auth_destroy(&auth);
        return SC_SOCKET_NONE;
    }

    // Best effort, error already logged
    net_set_recv_buf(socket, SC_DIRECT_UDP_VIDEO_RECV_BUF);

    // This does not block for a UDP socket. Once connected, only the datagrams
    // received from this address are accepted.
    if (!net_connect(socket, server->direct_host, server->direct_port)) {
        goto error;
    }

    uint8_t hello[SC_DIRECT_UDP_HANDSHAKE_SIZE];
    sc_write32be(hello, SC_DIRECT_UDP_HELLO_MAGIC);
    sc_write64be(&hello[4], server->direct_auth_token);
    sc_write32be(&hello[12], server->params.scid);

    // Only the magic (and the tag) differs
    uint8_t expected_ack[SC_DIRECT_UDP_HANDSHAKE_CONTENT_SIZE];
    memcpy(expected_ack, hello, sizeof(expected_ack));
    sc_write32be(expected_ack, SC_DIRECT_UDP_ACK_MAGIC);

    sc_udp_auth_sign(&auth, hello, SC_DIRECT_UDP_HANDSHAKE_CONTENT_SIZE);

    for (unsigned attempts = 40; attempts; --attempts) {
        if (sc_intr_is_interrupted(&server->intr)) {
            goto error;
        }

        sc_tick deadline = sc_tick_now() + SC_TICK_FROM_MS(50);

        // Ignore errors: datagrams may be lost anyway, and a previous "port
        // unreachable" may be reported here
        net_send(socket, hello, sizeof(hello));

        for (;;) {
            sc_tick remaining = deadline - sc_tick_now();
            if (remaining <= 0) {
                break;
            }

            // Round up to avoid a busy loop during the last millisecond
            int timeout_ms = SC_TICK_TO_MS(remaining) + 1;

            // Any UDP datagram fits, to detect any other datagram
            uint8_t buf[65536];
            ssize_t r = net_recv_timeout(socket, buf, sizeof(buf), timeout_ms);
            size_t len = MAX(r, 0);
            bool authentic = sc_udp_auth_verify(&auth, buf, &len);
            if (authentic && len == sizeof(expected_ack)
                    && !memcmp(buf, expected_ack, sizeof(expected_ack))) {
                LOGD("UDP video socket connected");
                sc_udp_auth_destroy(&auth);
                return socket;
            }

            if (authentic && len >= 4
                    && sc_read32be(buf) == SC_DIRECT_UDP_VIDEO_MAGIC) {
                // The acks have been lost, but the device only sends video once
                // it has accepted the client. This datagram is dropped, the
                // demuxer will recover like for any other loss.
                LOGD("UDP video socket connected (without ack)");
                sc_udp_auth_destroy(&auth);
                return socket;
            }

            if (r < 0) {
                // Typically "port unreachable", the server is not ready
                if (!sc_server_sleep(server, deadline)) {
                    goto error;
                }
                break;
            }
        }
    }

    LOGE("No response from the device over UDP (port %" PRIu16 ")",
         server->direct_port);

error:
    sc_udp_auth_destroy(&auth);
    net_close(socket);
    return SC_SOCKET_NONE;
}

static bool
sc_server_connect_to(struct sc_server *server, struct sc_server_info *info) {
    struct sc_adb_tunnel *tunnel = &server->tunnel;

    bool direct = server->params.direct_tcp;
    // There is no adb tunnel for a direct connection
    assert(tunnel->enabled == !direct);

    const char *serial = server->serial;
    assert(serial);

    bool video = server->params.video;
    bool audio = server->params.audio;
    bool control = server->params.control;

    sc_socket video_socket = SC_SOCKET_NONE;
    sc_socket audio_socket = SC_SOCKET_NONE;
    sc_socket control_socket = SC_SOCKET_NONE;
    sc_socket video_udp_socket = SC_SOCKET_NONE;
    if (!direct && !tunnel->forward) {
        if (video) {
            video_socket =
                net_accept_intr(&server->intr, tunnel->server_socket);
            if (video_socket == SC_SOCKET_NONE) {
                goto fail;
            }
        }

        if (audio) {
            audio_socket =
                net_accept_intr(&server->intr, tunnel->server_socket);
            if (audio_socket == SC_SOCKET_NONE) {
                goto fail;
            }
        }

        if (control) {
            control_socket =
                net_accept_intr(&server->intr, tunnel->server_socket);
            if (control_socket == SC_SOCKET_NONE) {
                goto fail;
            }
        }
    } else {
        uint32_t tunnel_host;
        uint16_t tunnel_port;
        if (direct) {
            tunnel_host = server->direct_host;
            tunnel_port = server->direct_port;
            LOGI("Connecting directly to %u.%u.%u.%u:%" PRIu16 "...",
                 (unsigned) (tunnel_host >> 24),
                 (unsigned) (tunnel_host >> 16) & 0xFF,
                 (unsigned) (tunnel_host >> 8) & 0xFF,
                 (unsigned) tunnel_host & 0xFF, tunnel_port);
        } else {
            tunnel_host = server->params.tunnel_host;
            if (!tunnel_host) {
                tunnel_host = IPV4_LOCALHOST;
            }

            tunnel_port = server->params.tunnel_port;
            if (!tunnel_port) {
                tunnel_port = tunnel->local_port;
            }
        }

        unsigned attempts = 100;
        sc_tick delay = SC_TICK_FROM_MS(100);
        sc_socket first_socket = connect_to_server(server, attempts, delay,
                                                   tunnel_host, tunnel_port);
        if (first_socket == SC_SOCKET_NONE) {
            if (direct && !sc_intr_is_interrupted(&server->intr)) {
                LOGE("Could not connect directly to the device. Make sure that "
                     "it is reachable from this computer over the network.");
            }
            goto fail;
        }

        if (video) {
            video_socket = first_socket;
        }

        if (audio) {
            if (!video) {
                audio_socket = first_socket;
            } else {
                audio_socket = net_socket();
                if (audio_socket == SC_SOCKET_NONE) {
                    goto fail;
                }
                bool ok = connect_socket(server, audio_socket, tunnel_host,
                                         tunnel_port);
                if (!ok) {
                    goto fail;
                }
            }
        }

        if (control) {
            if (!video && !audio) {
                control_socket = first_socket;
            } else {
                control_socket = net_socket();
                if (control_socket == SC_SOCKET_NONE) {
                    goto fail;
                }
                bool ok = connect_socket(server, control_socket, tunnel_host,
                                         tunnel_port);
                if (!ok) {
                    goto fail;
                }
            }
        }
    }

    if (control_socket != SC_SOCKET_NONE) {
        // Disable Nagle's algorithm for the control socket
        // (it only impacts the sending side, so it is useless to set it
        // for the other sockets)
        bool ok = net_set_tcp_nodelay(control_socket, true);
        (void) ok; // error already logged
    }

    if (tunnel->enabled) {
        // we don't need the adb tunnel anymore
        sc_adb_tunnel_close(tunnel, &server->intr, serial,
                            server->device_socket_name);
    }

    sc_socket first_socket = video ? video_socket
                           : audio ? audio_socket
                                   : control_socket;

    // The sockets will be closed on stop if device_read_info() fails
    bool ok = device_read_info(&server->intr, first_socket, info);
    if (!ok) {
        goto fail;
    }

    if (server->params.direct_udp && video) {
        video_udp_socket = sc_server_connect_udp(server);
        if (video_udp_socket == SC_SOCKET_NONE) {
            goto fail;
        }
    }

    assert(!video || video_socket != SC_SOCKET_NONE);
    assert(!audio || audio_socket != SC_SOCKET_NONE);
    assert(!control || control_socket != SC_SOCKET_NONE);

    server->video_socket = video_socket;
    server->audio_socket = audio_socket;
    server->control_socket = control_socket;
    server->video_udp_socket = video_udp_socket;

    return true;

fail:
    if (video_socket != SC_SOCKET_NONE) {
        if (!net_close(video_socket)) {
            LOGW("Could not close video socket");
        }
    }

    if (audio_socket != SC_SOCKET_NONE) {
        if (!net_close(audio_socket)) {
            LOGW("Could not close audio socket");
        }
    }

    if (control_socket != SC_SOCKET_NONE) {
        if (!net_close(control_socket)) {
            LOGW("Could not close control socket");
        }
    }

    if (tunnel->enabled) {
        // Always leave this function with tunnel disabled
        sc_adb_tunnel_close(tunnel, &server->intr, serial,
                            server->device_socket_name);
    }

    return false;
}

static void
sc_server_on_terminated(void *userdata) {
    struct sc_server *server = userdata;

    // If the server process dies before connecting to the server socket,
    // then the client will be stuck forever on accept(). To avoid the problem,
    // wake up the accept() call (or any other) when the server dies, like on
    // stop() (it is safe to call interrupt() twice).
    sc_intr_interrupt(&server->intr);

    server->cbs->on_disconnected(server, server->cbs_userdata);

    LOGD("Server terminated");
}

static uint16_t
get_adb_tcp_port(struct sc_server *server, const char *serial) {
    struct sc_intr *intr = &server->intr;

    char *current_port =
        sc_adb_getprop(intr, serial, "service.adb.tcp.port", SC_ADB_SILENT);
    if (!current_port) {
        return 0;
    }

    long value;
    bool ok = sc_str_parse_integer(current_port, &value);
    free(current_port);
    if (!ok) {
        return 0;
    }

    if (value < 0 || value > 0xFFFF) {
        return 0;
    }

    return value;
}

static bool
wait_tcpip_mode_enabled(struct sc_server *server, const char *serial,
                        uint16_t expected_port, unsigned attempts,
                        sc_tick delay) {
    uint16_t adb_port = get_adb_tcp_port(server, serial);
    if (adb_port == expected_port) {
        return true;
    }

    // Only print this log if TCP/IP is not enabled
    LOGI("Waiting for TCP/IP mode enabled...");

    do {
        sc_tick deadline = sc_tick_now() + delay;
        if (!sc_server_sleep(server, deadline)) {
            LOGI("TCP/IP mode waiting interrupted");
            return false;
        }

        adb_port = get_adb_tcp_port(server, serial);
        if (adb_port == expected_port) {
            return true;
        }
    } while (--attempts);
    return false;
}

static char *
append_port(const char *ip, uint16_t port) {
    char *ip_port;
    int ret = asprintf(&ip_port, "%s:%" PRIu16, ip, port);
    if (ret == -1) {
        LOG_OOM();
        return NULL;
    }

    return ip_port;
}

static char *
sc_server_switch_to_tcpip(struct sc_server *server, const char *serial) {
    assert(serial);

    struct sc_intr *intr = &server->intr;

    LOGI("Switching device %s to TCP/IP...", serial);

    char *ip = sc_adb_get_device_ip(intr, serial, 0);
    if (!ip) {
        LOGE("Device IP not found");
        return NULL;
    }

    uint16_t adb_port = get_adb_tcp_port(server, serial);
    if (adb_port) {
        LOGI("TCP/IP mode already enabled on port %" PRIu16, adb_port);
    } else {
        LOGI("Enabling TCP/IP mode on port " SC_STR(SC_ADB_PORT_DEFAULT) "...");

        bool ok = sc_adb_tcpip(intr, serial, SC_ADB_PORT_DEFAULT,
                               SC_ADB_NO_STDOUT);
        if (!ok) {
            LOGE("Could not restart adbd in TCP/IP mode");
            free(ip);
            return NULL;
        }

        unsigned attempts = 40;
        sc_tick delay = SC_TICK_FROM_MS(250);
        ok = wait_tcpip_mode_enabled(server, serial, SC_ADB_PORT_DEFAULT,
                                     attempts, delay);
        if (!ok) {
            free(ip);
            return NULL;
        }

        adb_port = SC_ADB_PORT_DEFAULT;
        LOGI("TCP/IP mode enabled on port " SC_STR(SC_ADB_PORT_DEFAULT));
    }

    char *ip_port = append_port(ip, adb_port);
    free(ip);
    return ip_port;
}

static bool
sc_server_connect_to_tcpip(struct sc_server *server, const char *ip_port,
                           bool disconnect) {
    struct sc_intr *intr = &server->intr;

    if (disconnect) {
        // Error expected if not connected, do not report any error
        sc_adb_disconnect(intr, ip_port, SC_ADB_SILENT);
    }

    LOGI("Connecting to %s...", ip_port);

    bool ok = sc_adb_connect(intr, ip_port, 0);
    if (!ok) {
        LOGE("Could not connect to %s", ip_port);
        return false;
    }

    LOGI("Connected to %s", ip_port);
    return true;
}

static bool
sc_server_configure_tcpip_known_address(struct sc_server *server,
                                        const char *addr, bool disconnect) {
    // Append ":5555" if no port is present
    bool contains_port = strchr(addr, ':');
    char *ip_port = contains_port ? strdup(addr)
                                  : append_port(addr, SC_ADB_PORT_DEFAULT);
    if (!ip_port) {
        LOG_OOM();
        return false;
    }

    server->serial = ip_port;
    return sc_server_connect_to_tcpip(server, ip_port, disconnect);
}

static bool
sc_server_configure_tcpip_unknown_address(struct sc_server *server,
                                          const char *serial) {
    bool is_already_tcpip =
        sc_adb_device_get_type(serial) == SC_ADB_DEVICE_TYPE_TCPIP;
    if (is_already_tcpip) {
        // Nothing to do
        LOGI("Device already connected via TCP/IP: %s", serial);
        server->serial = strdup(serial);
        if (!server->serial) {
            LOG_OOM();
            return false;
        }
        return true;
    }

    char *ip_port = sc_server_switch_to_tcpip(server, serial);
    if (!ip_port) {
        return false;
    }

    server->serial = ip_port;
    return sc_server_connect_to_tcpip(server, ip_port, false);
}

static void
sc_server_kill_adb_if_requested(struct sc_server *server) {
    if (server->params.kill_adb_on_close) {
        LOGI("Killing adb server...");
        unsigned flags = SC_ADB_NO_STDOUT | SC_ADB_NO_STDERR | SC_ADB_NO_LOGERR;
        sc_adb_kill_server(&server->intr, flags);
    }
}

static int
run_server(void *data) {
    struct sc_server *server = data;

    const struct sc_server_params *params = &server->params;

    // Execute "adb start-server" before "adb devices" so that daemon starting
    // output/errors is correctly printed in the console ("adb devices" output
    // is parsed, so it is not output)
    bool ok = sc_adb_start_server(&server->intr, 0);
    if (!ok) {
        LOGE("Could not start adb server");
        goto error_connection_failed;
    }

    // params->tcpip_dst implies params->tcpip
    assert(!params->tcpip_dst || params->tcpip);

    // If tcpip_dst parameter is given, then it must connect to this address.
    // Therefore, the device is unknown, so serial is meaningless at this point.
    assert(!params->req_serial || !params->tcpip_dst);

    // A device must be selected via a serial in all cases except when --tcpip=
    // is called with a parameter (in that case, the device may initially not
    // exist, and scrcpy will execute "adb connect").
    bool need_initial_serial = !params->tcpip_dst;

    if (need_initial_serial) {
        // At most one of the 3 following parameters may be set
        assert(!!params->req_serial
               + params->select_usb
               + params->select_tcpip <= 1);

        struct sc_adb_device_selector selector;
        if (params->req_serial) {
            selector.type = SC_ADB_DEVICE_SELECT_SERIAL;
            selector.serial = params->req_serial;
        } else if (params->select_usb) {
            selector.type = SC_ADB_DEVICE_SELECT_USB;
        } else if (params->select_tcpip) {
            selector.type = SC_ADB_DEVICE_SELECT_TCPIP;
        } else {
            // No explicit selection, check $ANDROID_SERIAL
            const char *env_serial = getenv("ANDROID_SERIAL");
            if (env_serial) {
                LOGI("Using ANDROID_SERIAL: %s", env_serial);
                selector.type = SC_ADB_DEVICE_SELECT_SERIAL;
                selector.serial = env_serial;
            } else {
                selector.type = SC_ADB_DEVICE_SELECT_ALL;
            }
        }
        struct sc_adb_device device;
        ok = sc_adb_select_device(&server->intr, &selector, 0, &device);
        if (!ok) {
            goto error_connection_failed;
        }

        if (params->tcpip) {
            assert(!params->tcpip_dst);
            ok = sc_server_configure_tcpip_unknown_address(server,
                                                           device.serial);
            sc_adb_device_destroy(&device);
            if (!ok) {
                goto error_connection_failed;
            }
            assert(server->serial);
        } else {
            // "move" the device.serial without copy
            server->serial = device.serial;
            // the serial must not be freed by the destructor
            device.serial = NULL;
            sc_adb_device_destroy(&device);
        }
    } else {
        // If the user passed a '+' (--tcpip=+ip), then disconnect first
        const char *tcpip_dst = params->tcpip_dst;
        bool plus = tcpip_dst[0] == '+';
        if (plus) {
            ++tcpip_dst;
        }
        ok = sc_server_configure_tcpip_known_address(server, tcpip_dst, plus);
        if (!ok) {
            goto error_connection_failed;
        }
    }

    const char *serial = server->serial;
    assert(serial);
    LOGD("Device serial: %s", serial);

    ok = push_server(server);
    if (!ok) {
        goto error_connection_failed;
    }

    // If --list-* is passed, then the server just prints the requested data
    // then exits.
    if (params->list) {
        sc_pid pid = execute_server(server, params);
        if (pid == SC_PROCESS_NONE) {
            goto error_connection_failed;
        }
        sc_exit_code exit_code = sc_process_wait(pid, true);
        if (exit_code) {
            if (exit_code != SC_EXIT_CODE_NONE) {
                LOGE("Server returned with value %" SC_PRIexitcode, exit_code);
            } else {
                LOGE("Server exited unexpectedly");
            }
            goto error_connection_failed;
        }
        // Wake up await_for_server()
        server->cbs->on_connected(server, server->cbs_userdata);
        return 0;
    }

    int r = asprintf(&server->device_socket_name, SC_SOCKET_NAME_PREFIX "%08x",
                     params->scid);
    if (r == -1) {
        LOG_OOM();
        goto error_connection_failed;
    }
    assert(r == sizeof(SC_SOCKET_NAME_PREFIX) - 1 + 8);
    assert(server->device_socket_name);

    if (params->direct_tcp) {
        ok = sc_server_init_direct(server);
    } else {
        ok = sc_adb_tunnel_open(&server->tunnel, &server->intr, serial,
                                server->device_socket_name, params->port_range,
                                params->force_adb_forward);
    }
    if (!ok) {
        goto error_connection_failed;
    }

    // server will connect to our server socket
    sc_pid pid = execute_server(server, params);
    if (pid == SC_PROCESS_NONE) {
        if (server->tunnel.enabled) {
            sc_adb_tunnel_close(&server->tunnel, &server->intr, serial,
                                server->device_socket_name);
        }
        goto error_connection_failed;
    }

    static const struct sc_process_listener listener = {
        .on_terminated = sc_server_on_terminated,
    };
    struct sc_process_observer observer;
    ok = sc_process_observer_init(&observer, pid, &listener, server);
    if (!ok) {
        sc_process_terminate(pid);
        sc_process_wait(pid, true); // ignore exit code
        if (server->tunnel.enabled) {
            sc_adb_tunnel_close(&server->tunnel, &server->intr, serial,
                                server->device_socket_name);
        }
        goto error_connection_failed;
    }

    ok = sc_server_connect_to(server, &server->info);
    // The tunnel is always closed by server_connect_to()
    if (!ok) {
        sc_process_terminate(pid);
        sc_process_wait(pid, true); // ignore exit code
        sc_process_observer_join(&observer);
        sc_process_observer_destroy(&observer);
        goto error_connection_failed;
    }

    // Now connected
    server->cbs->on_connected(server, server->cbs_userdata);

    // Wait for server_stop()
    sc_mutex_lock(&server->mutex);
    while (!server->stopped) {
        sc_cond_wait(&server->cond_stopped, &server->mutex);
    }
    sc_mutex_unlock(&server->mutex);

    // Interrupt sockets to wake up socket blocking calls on the server

    if (server->video_socket != SC_SOCKET_NONE) {
        // There is no video_socket if --no-video is set
        net_interrupt(server->video_socket);
    }

    if (server->video_udp_socket != SC_SOCKET_NONE) {
        // There is a video_udp_socket only if --direct-udp is set
        net_interrupt(server->video_udp_socket);
    }

    if (server->audio_socket != SC_SOCKET_NONE) {
        // There is no audio_socket if --no-audio is set
        net_interrupt(server->audio_socket);
    }

    if (server->control_socket != SC_SOCKET_NONE) {
        // There is no control_socket if --no-control is set
        net_interrupt(server->control_socket);
    }

    // Give some delay for the server to terminate properly
#define WATCHDOG_DELAY SC_TICK_FROM_SEC(1)
    sc_tick deadline = sc_tick_now() + WATCHDOG_DELAY;
    bool terminated = sc_process_observer_timedwait(&observer, deadline);

    // After this delay, kill the server if it's not dead already.
    // On some devices, closing the sockets is not sufficient to wake up the
    // blocking calls while the device is asleep.
    if (!terminated) {
        // The process may have terminated since the check, but it is not
        // reaped (closed) yet, so its PID is still valid, and it is ok to call
        // sc_process_terminate() even in that case.
        LOGW("Killing the server...");
        sc_process_terminate(pid);
    }

    sc_process_observer_join(&observer);
    sc_process_observer_destroy(&observer);

    sc_process_close(pid);

    sc_server_kill_adb_if_requested(server);

    return 0;

error_connection_failed:
    sc_server_kill_adb_if_requested(server);
    server->cbs->on_connection_failed(server, server->cbs_userdata);
    return -1;
}

bool
sc_server_start(struct sc_server *server) {
    bool ok =
        sc_thread_create(&server->thread, run_server, "scrcpy-server", server);
    if (!ok) {
        LOGE("Could not create server thread");
        return false;
    }

    return true;
}

void
sc_server_stop(struct sc_server *server) {
    sc_mutex_lock(&server->mutex);
    server->stopped = true;
    sc_cond_signal(&server->cond_stopped);
    sc_intr_interrupt(&server->intr);
    sc_mutex_unlock(&server->mutex);
}

void
sc_server_join(struct sc_server *server) {
    sc_thread_join(&server->thread, NULL);
}

void
sc_server_destroy(struct sc_server *server) {
    if (server->video_socket != SC_SOCKET_NONE) {
        net_close(server->video_socket);
    }
    if (server->audio_socket != SC_SOCKET_NONE) {
        net_close(server->audio_socket);
    }
    if (server->control_socket != SC_SOCKET_NONE) {
        net_close(server->control_socket);
    }
    if (server->video_udp_socket != SC_SOCKET_NONE) {
        net_close(server->video_udp_socket);
    }

    free(server->serial);
    free(server->device_socket_name);
    free(server->device_server_path);
    sc_intr_destroy(&server->intr);
    sc_cond_destroy(&server->cond_stopped);
    sc_mutex_destroy(&server->mutex);

    sc_adb_destroy();
}
