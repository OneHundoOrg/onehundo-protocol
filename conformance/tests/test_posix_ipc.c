/**
 * @file test_posix_ipc.c
 * @brief Loopback integration test for reference/c/transport_posix.c
 *        (AF_UNIX framing, EVENT_ACK, burst stream reassembly, JSON escaping,
 *         late daemon auto-reconnect, and shm_open Plane A ring).
 */

#define _POSIX_C_SOURCE 200809L

#include "onehundo/onehundo.h"
#include "onehundo_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

typedef struct mock_daemon_args {
    int listen_fd;
    uint32_t events_received;
    uint32_t hello_received;
    uint32_t arena_reg_received;
    uint32_t goodbye_received;
    uint32_t lifecycle_received;
    char last_hello_payload[1024];
    char last_event_payload[2560];
    char last_lifecycle_payload[256];
} mock_daemon_args_t;

/* HELLO_ACK payload the mock daemon answers HELLO with (NULL = no HELLO_ACK), and the regions
 * run_mock_session_as read back after its event was acked (ADR-007). */
static const char *g_hello_ack = NULL;
static onehundo_requested_region_t g_regions[4];
static uint32_t g_region_count = 0U;
static int32_t g_region_rc = 0;

static bool read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n <= 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static void *mock_daemon_thread(void *arg) {
    mock_daemon_args_t *args = (mock_daemon_args_t *)arg;
    int client_fd = accept(args->listen_fd, NULL, NULL);
    assert(client_fd >= 0);

    for (;;) {
        onehundo_wire_header_t hdr;
        char payload[2560];
        if (!read_exact(client_fd, &hdr, sizeof(hdr))) {
            break;
        }
        assert(hdr.magic == ONEHUNDO_WIRE_MAGIC);
        assert(hdr.version == ONEHUNDO_WIRE_VERSION);
        assert(hdr.payload_length < sizeof(payload));
        if (hdr.payload_length > 0U) {
            assert(read_exact(client_fd, payload, hdr.payload_length));
            payload[hdr.payload_length] = '\0';
        } else {
            payload[0] = '\0';
        }

        if (hdr.msg_type == ONEHUNDO_MSG_HELLO) {
            args->hello_received++;
            if (hdr.payload_length < sizeof(args->last_hello_payload)) {
                memcpy(args->last_hello_payload, payload, hdr.payload_length + 1U);
            }
            if (g_hello_ack) {
                onehundo_wire_header_t ack;
                size_t ack_len = strlen(g_hello_ack);
                memset(&ack, 0, sizeof(ack));
                ack.magic = ONEHUNDO_WIRE_MAGIC;
                ack.version = ONEHUNDO_WIRE_VERSION;
                ack.msg_type = ONEHUNDO_MSG_HELLO_ACK;
                ack.payload_length = (uint32_t)ack_len;
                assert(write(client_fd, &ack, sizeof(ack)) == (ssize_t)sizeof(ack));
                assert(write(client_fd, g_hello_ack, ack_len) == (ssize_t)ack_len);
            }
        } else if (hdr.msg_type == ONEHUNDO_MSG_ARENA_REGISTER) {
            args->arena_reg_received++;
        } else if (hdr.msg_type == ONEHUNDO_MSG_EVENT_PUBLISH) {
            onehundo_wire_header_t ack;
            char ack_json[128];
            int ack_len;
            args->events_received++;
            memcpy(args->last_event_payload, payload, hdr.payload_length + 1U);
            ack_len = snprintf(
                ack_json,
                sizeof(ack_json),
                "{\"status\":\"ok\",\"sequence_number\":%llu,\"deduplicated\":false}",
                (unsigned long long)hdr.sequence_number
            );
            assert(ack_len > 0 && (size_t)ack_len < sizeof(ack_json));
            memset(&ack, 0, sizeof(ack));
            ack.magic = ONEHUNDO_WIRE_MAGIC;
            ack.version = ONEHUNDO_WIRE_VERSION;
            ack.msg_type = ONEHUNDO_MSG_EVENT_ACK;
            ack.payload_length = (uint32_t)ack_len;
            ack.sequence_number = hdr.sequence_number;
            assert(write(client_fd, &ack, sizeof(ack)) == (ssize_t)sizeof(ack));
            assert(write(client_fd, ack_json, (size_t)ack_len) == (ssize_t)ack_len);
        } else if (hdr.msg_type == ONEHUNDO_MSG_LIFECYCLE_SIGNAL) {
            args->lifecycle_received++;
            if (hdr.payload_length < sizeof(args->last_lifecycle_payload)) {
                memcpy(args->last_lifecycle_payload, payload, hdr.payload_length + 1U);
            }
        } else if (hdr.msg_type == ONEHUNDO_MSG_GOODBYE) {
            args->goodbye_received++;
            break;
        }
    }

    close(client_fd);
    return NULL;
}

static void test_json_escaping_prevents_injection(void) {
    char sock_path[108];
    int listen_fd;
    struct sockaddr_un addr;
    pthread_t daemon_tid;
    mock_daemon_args_t dargs;
    onehundo_client_config_t cfg;
    onehundo_context_t *ctx = NULL;
    onehundo_diagnostics_t diag;
    int tries;

    snprintf(sock_path, sizeof(sock_path), "/tmp/onehundo_escape_%ld.sock", (long)getpid());
    unlink(sock_path);

    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1U);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);

    memset(&dargs, 0, sizeof(dargs));
    dargs.listen_fd = listen_fd;
    assert(pthread_create(&daemon_tid, NULL, mock_daemon_thread, &dargs) == 0);

    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = "sony.bloodborne\"ctrl";
    cfg.producer_id = "bbport\\esc";
    cfg.ipc_endpoint_path = sock_path;

    assert(onehundo_init(&ctx, &cfg, sizeof(cfg)) == ONEHUNDO_OK);
    assert(onehundo_state_observe(ctx, "player\"name", "Link\"}\n{\"injected\":true") == ONEHUNDO_OK);

    for (tries = 0; tries < 100; ++tries) {
        memset(&diag, 0, sizeof(diag));
        diag.struct_size = sizeof(diag);
        assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
        if (diag.events_acked == 1U) {
            break;
        }
        {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }

    assert(diag.events_acked == 1U);
    onehundo_shutdown(ctx);
    assert(pthread_join(daemon_tid, NULL) == 0);
    close(listen_fd);
    unlink(sock_path);

    assert(dargs.hello_received == 1U);
    assert(dargs.events_received == 1U);
    assert(strstr(dargs.last_hello_payload, "\"canonical_game_id\":\"sony.bloodborne\\\"ctrl\"") != NULL);
    assert(strstr(dargs.last_hello_payload, "\"producer_id\":\"bbport\\\\esc\"") != NULL);
    assert(strstr(dargs.last_event_payload, "\"key\":\"player\\\"name\"") != NULL);
    assert(strstr(dargs.last_event_payload, "\"string_value\":\"Link\\\"}\\n{\\\"injected\\\":true\"") != NULL);
    assert(strstr(dargs.last_event_payload, ",\"injected\":true") == NULL);
}

static void test_late_daemon_connect_and_reconnect(void) {
    char sock_path[108];
    int listen_fd;
    struct sockaddr_un addr;
    pthread_t daemon_tid;
    mock_daemon_args_t dargs;
    onehundo_client_config_t cfg;
    onehundo_context_t *ctx = NULL;
    onehundo_diagnostics_t diag;
    struct timespec wait_ts;
    int i;
    int tries;

    snprintf(sock_path, sizeof(sock_path), "/tmp/onehundo_late_%ld.sock", (long)getpid());
    unlink(sock_path);

    /* Initialize BEFORE the daemon socket exists */
    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = "sony.bloodborne";
    cfg.producer_id = "bbport_late_test";
    cfg.ipc_endpoint_path = sock_path;

    assert(onehundo_init(&ctx, &cfg, sizeof(cfg)) == ONEHUNDO_OK);

    memset(&diag, 0, sizeof(diag));
    diag.struct_size = sizeof(diag);
    assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
    assert(diag.is_connected == 0U);

    for (i = 0; i < 5; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "late_%02d", i + 1);
        assert(onehundo_unlock_request(ctx, id) == ONEHUNDO_OK);
    }

    /* Bind and start daemon after client already emitted 5 offline events */
    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1U);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);

    memset(&dargs, 0, sizeof(dargs));
    dargs.listen_fd = listen_fd;
    assert(pthread_create(&daemon_tid, NULL, mock_daemon_thread, &dargs) == 0);

    /* Wait > 500ms reconnect interval, then emit the 6th event */
    wait_ts.tv_sec = 0;
    wait_ts.tv_nsec = 600000000L;
    nanosleep(&wait_ts, NULL);

    assert(onehundo_unlock_request(ctx, "late_06") == ONEHUNDO_OK);

    for (tries = 0; tries < 200; ++tries) {
        memset(&diag, 0, sizeof(diag));
        diag.struct_size = sizeof(diag);
        assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
        if (diag.events_acked == 6U) {
            break;
        }
        {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }

    assert(diag.is_connected == 1U);
    assert(diag.events_emitted == 6U);
    assert(diag.events_dropped == 0U);
    assert(diag.events_acked == 6U);

    onehundo_shutdown(ctx);
    assert(pthread_join(daemon_tid, NULL) == 0);
    close(listen_fd);
    unlink(sock_path);

    assert(dargs.hello_received == 1U);
    assert(dargs.events_received == 6U);
    assert(dargs.goodbye_received == 1U);
}

static void test_xdg_runtime_socket_discovery(void) {
    const char *orig_sock = getenv("ONEHUNDO_SOCKET");
    const char *orig_xdg = getenv("XDG_RUNTIME_DIR");
    char saved_sock[256];
    char saved_xdg[256];
    int has_orig_sock = 0;
    int has_orig_xdg = 0;
    char tmpdir[64];
    char xdg_sock[108];
    int listen_fd;
    struct sockaddr_un addr;
    pthread_t daemon_tid;
    mock_daemon_args_t dargs;
    onehundo_client_config_t cfg;
    onehundo_context_t *ctx = NULL;
    onehundo_diagnostics_t diag;
    int tries;

    if (orig_sock) {
        snprintf(saved_sock, sizeof(saved_sock), "%s", orig_sock);
        has_orig_sock = 1;
    }
    if (orig_xdg) {
        snprintf(saved_xdg, sizeof(saved_xdg), "%s", orig_xdg);
        has_orig_xdg = 1;
    }

    snprintf(tmpdir, sizeof(tmpdir), "/tmp/oh_xdg_%ld", (long)getpid());
    assert(mkdir(tmpdir, 0700) == 0);
    assert(snprintf(xdg_sock, sizeof(xdg_sock), "%s/onehundo.sock", tmpdir) < (int)sizeof(xdg_sock));
    unlink(xdg_sock);

    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, xdg_sock, sizeof(addr.sun_path) - 1U);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);

    memset(&dargs, 0, sizeof(dargs));
    dargs.listen_fd = listen_fd;
    assert(pthread_create(&daemon_tid, NULL, mock_daemon_thread, &dargs) == 0);

    unsetenv("ONEHUNDO_SOCKET");
    setenv("XDG_RUNTIME_DIR", tmpdir, 1);

    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = "sony.bloodborne";
    cfg.producer_id = "bbport_xdg_test";
    cfg.ipc_endpoint_path = "";

    assert(onehundo_init(&ctx, &cfg, sizeof(cfg)) == ONEHUNDO_OK);
    assert(onehundo_unlock_request(ctx, "a01") == ONEHUNDO_OK);

    for (tries = 0; tries < 100; ++tries) {
        memset(&diag, 0, sizeof(diag));
        diag.struct_size = sizeof(diag);
        assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
        if (diag.events_acked == 1U) {
            break;
        }
        {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }

    assert(diag.is_connected == 1U);
    assert(diag.events_acked == 1U);

    onehundo_shutdown(ctx);
    assert(pthread_join(daemon_tid, NULL) == 0);
    close(listen_fd);
    unlink(xdg_sock);
    rmdir(tmpdir);

    assert(dargs.hello_received == 1U);
    assert(dargs.events_received == 1U);
    assert(dargs.goodbye_received == 1U);

    if (has_orig_sock) {
        setenv("ONEHUNDO_SOCKET", saved_sock, 1);
    } else {
        unsetenv("ONEHUNDO_SOCKET");
    }
    if (has_orig_xdg) {
        setenv("XDG_RUNTIME_DIR", saved_xdg, 1);
    } else {
        unsetenv("XDG_RUNTIME_DIR");
    }
}

/* One session against a fresh mock daemon: init with `session_id` (NULL = generated), `game_id`
 * and `rom_hash` (either may be NULL), send one event and, when `signal` is non-zero, one
 * lifecycle signal, then shut down. */
static void run_mock_session_as(
    const char *game_id,
    const char *rom_hash,
    const char *session_id,
    uint32_t signal,
    mock_daemon_args_t *out
) {
    char sock_path[108];
    int listen_fd;
    struct sockaddr_un addr;
    pthread_t daemon_tid;
    onehundo_client_config_t cfg;
    onehundo_context_t *ctx = NULL;
    onehundo_diagnostics_t diag;
    int tries;

    snprintf(sock_path, sizeof(sock_path), "/tmp/onehundo_sess_%ld.sock", (long)getpid());
    unlink(sock_path);
    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1U);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);

    memset(out, 0, sizeof(*out));
    out->listen_fd = listen_fd;
    assert(pthread_create(&daemon_tid, NULL, mock_daemon_thread, out) == 0);

    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = game_id;
    cfg.rom_hash = rom_hash;
    cfg.producer_id = "port_quickstart_pc";
    cfg.session_id = session_id;
    cfg.ipc_endpoint_path = sock_path;
    assert(onehundo_init(&ctx, &cfg, sizeof(cfg)) == ONEHUNDO_OK);
    if (signal != 0U) {
        assert(onehundo_emit_lifecycle_signal(ctx, signal, 0U) == ONEHUNDO_OK);
    }
    assert(onehundo_unlock_request(ctx, "boss_down") == ONEHUNDO_OK);
    for (tries = 0; tries < 200; ++tries) {
        memset(&diag, 0, sizeof(diag));
        diag.struct_size = sizeof(diag);
        assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
        if (diag.events_acked == 1U) {
            break;
        }
        {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }
    assert(diag.events_acked == 1U);
    memset(g_regions, 0, sizeof(g_regions));
    g_region_rc = onehundo_arena_get_requested_regions(
        ctx, g_regions, sizeof(g_regions[0]), 4U, &g_region_count);
    onehundo_shutdown(ctx);
    assert(pthread_join(daemon_tid, NULL) == 0);
    close(listen_fd);
    unlink(sock_path);
    assert(out->hello_received == 1U);
}

static void run_mock_session(const char *session_id, uint32_t signal, mock_daemon_args_t *out) {
    run_mock_session_as("example.port_quickstart", NULL, session_id, signal, out);
}

/* Copies the "session_id" value of a JSON payload into out[37]; false if absent or not 36 chars. */
static bool extract_session_id(const char *json, char out[37]) {
    const char *p = strstr(json, "\"session_id\":\"");
    const char *end;
    if (!p) {
        return false;
    }
    p += strlen("\"session_id\":\"");
    end = strchr(p, '"');
    if (!end || end - p != 36) {
        return false;
    }
    memcpy(out, p, 36U);
    out[36] = '\0';
    return true;
}

/* Lowercase RFC 4122 v4: xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx, y in [89ab]. */
static bool is_uuid_v4(const char *s) {
    size_t i;
    if (strlen(s) != 36U) {
        return false;
    }
    for (i = 0U; i < 36U; ++i) {
        char c = s[i];
        if (i == 8U || i == 13U || i == 18U || i == 23U) {
            if (c != '-') {
                return false;
            }
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return s[14] == '4' && (s[19] == '8' || s[19] == '9' || s[19] == 'a' || s[19] == 'b');
}

static void test_null_session_id_generates_fresh_uuid_v4(void) {
    mock_daemon_args_t first;
    mock_daemon_args_t second;
    mock_daemon_args_t explicit_id;
    char id_a[37];
    char id_b[37];
    char id_event[37];

    run_mock_session(NULL, 0U, &first);
    run_mock_session("", 0U, &second);
    assert(extract_session_id(first.last_hello_payload, id_a));
    assert(extract_session_id(second.last_hello_payload, id_b));
    assert(is_uuid_v4(id_a));
    assert(is_uuid_v4(id_b));
    assert(strcmp(id_a, id_b) != 0);
    assert(strcmp(id_a, "00000000-0000-4000-8000-000000000001") != 0);
    /* Events carry the same generated session as HELLO. */
    assert(extract_session_id(first.last_event_payload, id_event));
    assert(strcmp(id_a, id_event) == 0);

    /* An explicit session ID is used as given. */
    run_mock_session("550e8400-e29b-41d4-a716-446655440000", 0U, &explicit_id);
    assert(strstr(explicit_id.last_hello_payload, "\"session_id\":\"550e8400-e29b-41d4-a716-446655440000\"") != NULL);
}

/* ADR-007: a shared-runtime bridge names the game by ROM hash and may leave canonical_game_id
 * NULL; HELLO then carries "rom_hash" and an empty game ID. Without rom_hash, HELLO is unchanged. */
static void test_rom_hash_in_hello(void) {
    mock_daemon_args_t d;
    const char *sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    run_mock_session_as(NULL, sha, NULL, 0U, &d);
    assert(strstr(d.last_hello_payload, "\"canonical_game_id\":\"\"") != NULL);
    assert(strstr(d.last_hello_payload, "\"rom_hash\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}") != NULL);

    run_mock_session_as("example.port_quickstart", sha, NULL, 0U, &d);
    assert(strstr(d.last_hello_payload, "\"canonical_game_id\":\"example.port_quickstart\"") != NULL);
    assert(strstr(d.last_hello_payload, "\"rom_hash\":") != NULL);

    run_mock_session(NULL, 0U, &d);
    assert(strstr(d.last_hello_payload, "rom_hash") == NULL);
}

/* ADR-007: the daemon lists the matched pack's memory ranges in HELLO_ACK; the bridge reads them. */
static void test_requested_regions_from_hello_ack(void) {
    mock_daemon_args_t d;
    const char *sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    /* No HELLO_ACK: nothing requested. */
    g_hello_ack = NULL;
    run_mock_session_as(NULL, sha, NULL, 0U, &d);
    assert(g_region_rc == ONEHUNDO_OK && g_region_count == 0U);

    /* serde_json orders keys alphabetically; the parser takes any order. */
    g_hello_ack =
        "{\"daemon_version\":\"0.1.0\",\"matched_pack_id\":\"n64.sample\",\"memory_regions\":["
        "{\"guest_base_address\":\"0x801EF670\",\"offset_in_payload\":0,\"region_id\":0,\"size_bytes\":5120},"
        "{\"region_id\":1,\"size_bytes\":512,\"offset_in_payload\":5120,\"guest_base_address\":\"0x80400000\"},"
        "{\"region_id\":2,\"guest_base_address\":\"0x80000000\",\"offset_in_payload\":5632,\"size_bytes\":0},"
        "{\"region_id\":3,\"guest_base_address\":\"0x803E0000\",\"offset_in_payload\":5632}"
        "],\"progression_mode\":\"STANDARD\",\"session_id\":\"x\",\"trust_tier\":\"LOCAL\"}";
    run_mock_session_as(NULL, sha, NULL, 0U, &d);
    /* size 0 and a missing size are left out */
    assert(g_region_rc == ONEHUNDO_OK && g_region_count == 2U);
    assert(g_regions[0].struct_size == sizeof(onehundo_requested_region_t));
    assert(g_regions[0].region_id == 0U && g_regions[0].guest_base_address == 0x801EF670ULL);
    assert(g_regions[0].size_bytes == 5120U && g_regions[0].offset_in_payload == 0U);
    assert(g_regions[1].region_id == 1U && g_regions[1].guest_base_address == 0x80400000ULL);
    assert(g_regions[1].size_bytes == 512U && g_regions[1].offset_in_payload == 5120U);

    /* A HELLO_ACK without memory_regions (no pack, or not Plane A): nothing requested. */
    g_hello_ack = "{\"daemon_version\":\"0.1.0\",\"matched_pack_id\":null,\"session_id\":\"x\"}";
    run_mock_session_as(NULL, sha, NULL, 0U, &d);
    assert(g_region_rc == ONEHUNDO_OK && g_region_count == 0U);
    g_hello_ack = NULL;
}

static void test_cheat_toggle_lifecycle_signal(void) {
    mock_daemon_args_t d;
    run_mock_session(NULL, ONEHUNDO_SIGNAL_CHEAT_TOGGLE, &d);
    assert(d.lifecycle_received == 1U);
    /* The new signal value plus the cheat_toggle field older daemons already act on. */
    assert(strcmp(d.last_lifecycle_payload, "{\"signal\":6,\"frame_gap_count\":0,\"cheat_toggle\":true}") == 0);

    run_mock_session(NULL, ONEHUNDO_SIGNAL_SAVE_STATE_LOAD, &d);
    assert(strcmp(d.last_lifecycle_payload, "{\"signal\":2,\"frame_gap_count\":0}") == 0);
}

int main(void) {
    char sock_path[108];
    int listen_fd;
    struct sockaddr_un addr;
    pthread_t daemon_tid;
    mock_daemon_args_t dargs;
    onehundo_client_config_t cfg;
    onehundo_context_t *ctx = NULL;
    onehundo_region_descriptor_t region;
    onehundo_diagnostics_t diag;
    uint32_t slot_idx = 0U;
    void *slot_buf = NULL;
    size_t slot_cap = 0U;
    onehundo_snapshot_slot_header_t shdr;
    int i;
    int tries;

    snprintf(sock_path, sizeof(sock_path), "/tmp/onehundo_test_%ld.sock", (long)getpid());
    unlink(sock_path);

    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1U);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);

    memset(&dargs, 0, sizeof(dargs));
    dargs.listen_fd = listen_fd;
    assert(pthread_create(&daemon_tid, NULL, mock_daemon_thread, &dargs) == 0);

    onehundo_client_config_init(&cfg);
    cfg.canonical_game_id = "sony.bloodborne";
    cfg.producer_id = "bbport_posix_test";
    cfg.ingestion_plane = ONEHUNDO_PLANE_MEMORY_ARENA;
    cfg.ipc_endpoint_path = sock_path;

    assert(onehundo_init(&ctx, &cfg, sizeof(cfg)) == ONEHUNDO_OK);

    memset(&region, 0, sizeof(region));
    region.struct_size = sizeof(region);
    region.api_version = ONEHUNDO_API_VERSION;
    region.region_id = 0U;
    region.guest_base_address = 0x10000000ULL;
    region.size_bytes = 2048U;
    region.endianness = ONEHUNDO_ENDIAN_LITTLE;
    region.coherence = ONEHUNDO_COHERENCE_COHERENT;
    region.region_name = "TestRAM";
    assert(onehundo_arena_register_region(ctx, &region, sizeof(region)) == ONEHUNDO_OK);

    assert(onehundo_arena_acquire_slot(ctx, &slot_idx, &slot_buf, &slot_cap) == ONEHUNDO_OK);
    memset(slot_buf, 0x42, 32U);
    memset(&shdr, 0, sizeof(shdr));
    shdr.struct_size = sizeof(shdr);
    shdr.api_version = ONEHUNDO_API_VERSION;
    shdr.sequence_number = 1U;
    shdr.lifecycle_signal = ONEHUNDO_SIGNAL_NORMAL_FRAME;
    shdr.payload_size_bytes = 32U;
    assert(onehundo_arena_publish_slot(ctx, slot_idx, &shdr) == ONEHUNDO_OK);

    assert(onehundo_stat_inc(ctx, "bosses_defeated", 1) == ONEHUNDO_OK);
    assert(onehundo_unlock_request(ctx, "ach_cleric_beast") == ONEHUNDO_OK);
    for (i = 0; i < 58; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "a%02d", (i % 40) + 1);
        assert(onehundo_unlock_request(ctx, id) == ONEHUNDO_OK);
    }

    for (tries = 0; tries < 200; ++tries) {
        memset(&diag, 0, sizeof(diag));
        diag.struct_size = sizeof(diag);
        assert(onehundo_get_diagnostics(ctx, &diag, sizeof(diag)) == ONEHUNDO_OK);
        if (diag.events_acked == 60U) {
            break;
        }
        {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }

    assert(diag.is_connected == 1U);
    assert(diag.events_emitted == 60U);
    assert(diag.events_acked == 60U);
    assert(diag.frame_snapshots_published == 1U);

    onehundo_shutdown(ctx);
    assert(pthread_join(daemon_tid, NULL) == 0);
    close(listen_fd);
    unlink(sock_path);

    assert(dargs.hello_received == 1U);
    assert(dargs.arena_reg_received == 1U);
    assert(dargs.events_received == 60U);
    assert(dargs.goodbye_received == 1U);

    test_xdg_runtime_socket_discovery();
    test_json_escaping_prevents_injection();
    test_late_daemon_connect_and_reconnect();
    test_null_session_id_generates_fresh_uuid_v4();
    test_rom_hash_in_hello();
    test_requested_regions_from_hello_ack();
    test_cheat_toggle_lifecycle_signal();
    printf("POSIX IPC & shm_open test PASSED.\n");
    return 0;
}
