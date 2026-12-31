/**
 * @file transport_win32.c
 * @brief Windows Win32 reference transport (Named Pipe + CreateFileMappingW arena).
 *
 * Implements the OneHundo C99 public API over \\.\pipe\onehundo for control and
 * semantic events, and Win32 named file mappings for Plane A shared memory rings.
 */

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "onehundo_internal.h"
#include "onehundo_json_fmt.h"
#include "onehundo_uuid.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* RtlGenRandom (advapi32 SystemFunction036): the OS CSPRNG, linked by default by MSVC and MinGW.
 * Declared here as libsodium does, because <ntsecapi.h> clashes with WIN32_LEAN_AND_MEAN. */
#define RtlGenRandom SystemFunction036
#ifdef __cplusplus
extern "C"
#endif
BOOLEAN NTAPI RtlGenRandom(PVOID RandomBuffer, ULONG RandomBufferLength);
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

#define ONEHUNDO_WIN32_OFFLINE_RING_CAP      256U
#define ONEHUNDO_WIN32_RECONNECT_INTERVAL_MS 500ULL

typedef struct onehundo_win32_queued_frame {
    uint16_t msg_type;
    uint64_t seq;
    uint32_t payload_len;
    char payload[2560];
} onehundo_win32_queued_frame_t;

struct onehundo_context {
    char canonical_game_id[128];
    oh_requested_regions_t requested_regions;
    char rom_hash[ONEHUNDO_ROM_HASH_MAX_LEN + 1U];
    char producer_id[128];
    char session_id[64];
    char pipe_path[256];
    char shm_name[128];
    wchar_t shm_name_w[128];
    uint32_t ingestion_plane;
    uint32_t progression_mode;
    uint32_t trust_tier;

    HANDLE pipe_handle;
    HANDLE shm_handle;
    onehundo_arena_shm_layout_t *shm_arena;
    uint32_t producer_slot_cursor;

    volatile uint64_t next_seq;
    volatile uint64_t events_emitted;
    volatile uint64_t events_acked;
    volatile uint64_t events_dropped;
    volatile uint64_t frame_snapshots_published;
    volatile uint64_t frame_gaps_recorded;
    volatile uint32_t is_connected;
    uint8_t rx_buf[8192];
    size_t rx_len;

    onehundo_win32_queued_frame_t offline_ring[ONEHUNDO_WIN32_OFFLINE_RING_CAP];
    uint32_t ring_head;
    uint32_t ring_tail;
    uint32_t ring_count;
    bool reconnect_attempted;
    ULONGLONG last_reconnect_attempt_ms;
    bool has_arena_region;
    onehundo_region_descriptor_t saved_region;
};

static void win32_safe_strcpy(char *dst, size_t dst_cap, const char *src) {
    size_t len;
    if (!dst || dst_cap == 0U) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= dst_cap) {
        len = dst_cap - 1U;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void win32_disconnect(onehundo_context_t *ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->pipe_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(ctx->pipe_handle);
        ctx->pipe_handle = INVALID_HANDLE_VALUE;
    }
    ctx->rx_len = 0U;
    ctx->is_connected = 0U;
}

static int32_t win32_send_frame(
    onehundo_context_t *ctx,
    uint16_t msg_type,
    uint64_t seq,
    const void *payload,
    uint32_t payload_len
) {
    onehundo_wire_header_t hdr;
    DWORD written = 0;

    if (!ctx || ctx->pipe_handle == INVALID_HANDLE_VALUE) {
        return ONEHUNDO_ERR_NOT_CONNECTED;
    }

    hdr.magic = ONEHUNDO_WIRE_MAGIC;
    hdr.version = ONEHUNDO_WIRE_VERSION;
    hdr.msg_type = msg_type;
    hdr.flags = 0U;
    hdr.payload_length = payload_len;
    hdr.sequence_number = seq;

    if (!WriteFile(ctx->pipe_handle, &hdr, (DWORD)sizeof(hdr), &written, NULL) ||
        written != sizeof(hdr)) {
        win32_disconnect(ctx);
        return ONEHUNDO_ERR_TRANSPORT_FAILURE;
    }
    if (payload && payload_len > 0U) {
        if (!WriteFile(ctx->pipe_handle, payload, (DWORD)payload_len, &written, NULL) ||
            written != payload_len) {
            win32_disconnect(ctx);
            return ONEHUNDO_ERR_TRANSPORT_FAILURE;
        }
    }
    return ONEHUNDO_OK;
}

static int32_t win32_enqueue_offline(
    onehundo_context_t *ctx,
    uint16_t msg_type,
    uint64_t seq,
    const char *payload,
    uint32_t payload_len
) {
    onehundo_win32_queued_frame_t *slot;
    if (!ctx) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (ctx->ring_count >= ONEHUNDO_WIN32_OFFLINE_RING_CAP) {
        return ONEHUNDO_ERR_QUEUE_FULL;
    }
    if (payload_len >= (uint32_t)sizeof(ctx->offline_ring[0].payload)) {
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }
    slot = &ctx->offline_ring[ctx->ring_tail];
    slot->msg_type = msg_type;
    slot->seq = seq;
    slot->payload_len = payload_len;
    if (payload && payload_len > 0U) {
        memcpy(slot->payload, payload, payload_len);
    }
    slot->payload[payload_len] = '\0';
    ctx->ring_tail = (ctx->ring_tail + 1U) % ONEHUNDO_WIN32_OFFLINE_RING_CAP;
    ctx->ring_count++;
    return ONEHUNDO_OK;
}

static int win32_build_arena_register_json(
    const onehundo_context_t *ctx,
    const onehundo_region_descriptor_t *desc,
    char *out,
    size_t out_cap
) {
    char esc_shm[256];
    int len;
    if (!ctx || !desc || !out || out_cap == 0U) {
        return -1;
    }
    if (!oh_json_escape_str(esc_shm, sizeof(esc_shm), ctx->shm_name)) {
        return -1;
    }
    len = snprintf(
        out,
        out_cap,
        "{\"shm_name\":\"%s\",\"region_id\":%u,\"guest_base_address\":\"0x%llx\",\"size_bytes\":%llu,\"endianness\":%u}",
        esc_shm,
        (unsigned)desc->region_id,
        (unsigned long long)desc->guest_base_address,
        (unsigned long long)desc->size_bytes,
        (unsigned)desc->endianness
    );
    if (len < 0 || (size_t)len >= out_cap) {
        return -1;
    }
    return len;
}

static void win32_flush_offline_ring(onehundo_context_t *ctx) {
    while (ctx && ctx->pipe_handle != INVALID_HANDLE_VALUE && ctx->ring_count > 0U) {
        const onehundo_win32_queued_frame_t *frame = &ctx->offline_ring[ctx->ring_head];
        int32_t rc = win32_send_frame(ctx, frame->msg_type, frame->seq, frame->payload, frame->payload_len);
        if (rc != ONEHUNDO_OK) {
            break;
        }
        ctx->ring_head = (ctx->ring_head + 1U) % ONEHUNDO_WIN32_OFFLINE_RING_CAP;
        ctx->ring_count--;
    }
}

static bool win32_try_connect_and_hello(onehundo_context_t *ctx, bool force) {
    wchar_t pipe_w[256];
    char esc_game[256];
    char esc_prod[256];
    char esc_sess[128];
    char hello_json[1024];
    int hello_len;
    HANDLE handle;
    DWORD mode;
    ULONGLONG now_ms;

    if (!ctx) {
        return false;
    }
    if (ctx->pipe_handle != INVALID_HANDLE_VALUE) {
        return true;
    }

    now_ms = GetTickCount64();
    if (!force &&
        ctx->reconnect_attempted &&
        now_ms >= ctx->last_reconnect_attempt_ms &&
        (now_ms - ctx->last_reconnect_attempt_ms) < ONEHUNDO_WIN32_RECONNECT_INTERVAL_MS) {
        return false;
    }
    ctx->reconnect_attempted = true;
    ctx->last_reconnect_attempt_ms = now_ms;

    MultiByteToWideChar(CP_UTF8, 0, ctx->pipe_path, -1, pipe_w, (int)(sizeof(pipe_w) / sizeof(pipe_w[0])));
    handle = CreateFileW(
        pipe_w,
        GENERIC_READ | GENERIC_WRITE,
        0,
        NULL,
        OPEN_EXISTING,
        0,
        NULL
    );
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }

    mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    (void)SetNamedPipeHandleState(handle, &mode, NULL, NULL);
    ctx->pipe_handle = handle;
    ctx->is_connected = 1U;

    if (oh_json_escape_str(esc_game, sizeof(esc_game), ctx->canonical_game_id) &&
        oh_json_escape_str(esc_prod, sizeof(esc_prod), ctx->producer_id) &&
        oh_json_escape_str(esc_sess, sizeof(esc_sess), ctx->session_id)) {
        hello_len = snprintf(
            hello_json,
            sizeof(hello_json),
            "{\"canonical_game_id\":\"%s\",\"producer_id\":\"%s\",\"session_id\":\"%s\",\"plane\":%u,\"progression_mode\":%u,\"trust_tier\":%u%s%s%s}",
            esc_game,
            esc_prod,
            esc_sess,
            (unsigned)ctx->ingestion_plane,
            (unsigned)ctx->progression_mode,
            (unsigned)ctx->trust_tier,
            /* rom_hash is checked hex at init, so it needs no escaping (ADR-007) */
            (ctx->rom_hash[0] != '\0') ? ",\"rom_hash\":\"" : "",
            ctx->rom_hash,
            (ctx->rom_hash[0] != '\0') ? "\"" : ""
        );
        if (hello_len > 0 && (size_t)hello_len < sizeof(hello_json)) {
            (void)win32_send_frame(ctx, ONEHUNDO_MSG_HELLO, 0U, hello_json, (uint32_t)hello_len);
        }
    }

    if (ctx->pipe_handle != INVALID_HANDLE_VALUE && ctx->has_arena_region) {
        char arena_json[512];
        int arena_len = win32_build_arena_register_json(ctx, &ctx->saved_region, arena_json, sizeof(arena_json));
        if (arena_len > 0) {
            (void)win32_send_frame(ctx, ONEHUNDO_MSG_ARENA_REGISTER, 0U, arena_json, (uint32_t)arena_len);
        }
    }

    win32_flush_offline_ring(ctx);
    return ctx->pipe_handle != INVALID_HANDLE_VALUE;
}

static void win32_poll_acks(onehundo_context_t *ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->pipe_handle == INVALID_HANDLE_VALUE) {
        (void)win32_try_connect_and_hello(ctx, false);
    }
    if (ctx->pipe_handle == INVALID_HANDLE_VALUE) {
        return;
    }
    if (ctx->ring_count > 0U) {
        win32_flush_offline_ring(ctx);
        if (ctx->pipe_handle == INVALID_HANDLE_VALUE) {
            return;
        }
    }

    for (;;) {
        DWORD avail = 0;
        DWORD read_bytes = 0;
        size_t space = sizeof(ctx->rx_buf) - ctx->rx_len;

        if (space > 0U) {
            DWORD to_read;
            if (!PeekNamedPipe(ctx->pipe_handle, NULL, 0, NULL, &avail, NULL)) {
                win32_disconnect(ctx);
                break;
            }
            if (avail == 0) {
                break;
            }
            to_read = (avail < (DWORD)space) ? avail : (DWORD)space;
            if (!ReadFile(ctx->pipe_handle, ctx->rx_buf + ctx->rx_len, to_read, &read_bytes, NULL) ||
                read_bytes == 0) {
                win32_disconnect(ctx);
                break;
            }
            ctx->rx_len += (size_t)read_bytes;
        }

        while (ctx->rx_len >= sizeof(onehundo_wire_header_t)) {
            onehundo_wire_header_t hdr;
            size_t frame_len;
            memcpy(&hdr, ctx->rx_buf, sizeof(hdr));
            if (hdr.magic != ONEHUNDO_WIRE_MAGIC || hdr.payload_length > 4096U) {
                win32_disconnect(ctx);
                return;
            }
            frame_len = sizeof(hdr) + (size_t)hdr.payload_length;
            if (ctx->rx_len < frame_len) {
                break;
            }
            if (hdr.msg_type == ONEHUNDO_MSG_EVENT_ACK) {
                InterlockedIncrement64((volatile LONG64 *)&ctx->events_acked);
            }
            if (hdr.msg_type == ONEHUNDO_MSG_HELLO_ACK) {
                /* ADR-007: the ranges the daemon wants published for this session */
                char ack_json[4097];
                memcpy(ack_json, ctx->rx_buf + sizeof(hdr), (size_t)hdr.payload_length);
                ack_json[hdr.payload_length] = '\0';
                oh_parse_requested_regions(ack_json, &ctx->requested_regions);
            }
            if (ctx->rx_len > frame_len) {
                memmove(ctx->rx_buf, ctx->rx_buf + frame_len, ctx->rx_len - frame_len);
            }
            ctx->rx_len -= frame_len;
        }

        if (avail == 0) {
            break;
        }
    }
}

void onehundo_client_config_init(onehundo_client_config_t *config) {
    if (!config) {
        return;
    }
    memset(config, 0, sizeof(*config));
    config->struct_size = (uint32_t)sizeof(onehundo_client_config_t);
    config->api_version = ONEHUNDO_API_VERSION;
    config->ingestion_plane = ONEHUNDO_PLANE_SEMANTIC_EVENT;
    config->progression_mode = ONEHUNDO_PROGRESSION_MODE_STANDARD;
    config->trust_tier = ONEHUNDO_TRUST_TIER_LOCAL;
    config->event_queue_capacity = ONEHUNDO_STUB_EVENT_CAP;
}

/* A fresh RFC 4122 UUID v4 for a session whose config gave none (see onehundo_uuid.h). */
static void win32_generate_session_id(const onehundo_context_t *ctx, char out[OH_UUID_STR_LEN]) {
    unsigned char bytes[16];
    if (!RtlGenRandom(bytes, (ULONG)sizeof(bytes))) {
        LARGE_INTEGER qpc;
        FILETIME ft;
        uint64_t wall;
        qpc.QuadPart = 0;
        (void)QueryPerformanceCounter(&qpc);
        GetSystemTimeAsFileTime(&ft);
        wall = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
        oh_uuid_fallback_fill(
            bytes,
            wall,
            (uint64_t)qpc.QuadPart,
            ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)(uintptr_t)ctx
        );
    }
    oh_uuid_v4_format(bytes, out);
}

int32_t onehundo_init(
    onehundo_context_t **out_ctx,
    const onehundo_client_config_t *config,
    size_t config_size
) {
    onehundo_context_t *ctx;
    const char *rom_hash = NULL;
    int32_t rc;
    uint32_t i;

    if (!out_ctx || !config) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    rc = oh_check_client_config(config, config_size, &rom_hash);
    if (rc != ONEHUNDO_OK) {
        return rc;
    }

    ctx = (onehundo_context_t *)calloc(1, sizeof(onehundo_context_t));
    if (!ctx) {
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }

    ctx->pipe_handle = INVALID_HANDLE_VALUE;
    ctx->shm_handle = NULL;
    win32_safe_strcpy(ctx->canonical_game_id, sizeof(ctx->canonical_game_id), config->canonical_game_id);
    win32_safe_strcpy(ctx->producer_id, sizeof(ctx->producer_id), config->producer_id);
    win32_safe_strcpy(ctx->rom_hash, sizeof(ctx->rom_hash), rom_hash);
    if (config->session_id && config->session_id[0] != '\0') {
        win32_safe_strcpy(ctx->session_id, sizeof(ctx->session_id), config->session_id);
    } else {
        win32_generate_session_id(ctx, ctx->session_id);
    }

    ctx->ingestion_plane = config->ingestion_plane;
    ctx->progression_mode = config->progression_mode ? config->progression_mode : ONEHUNDO_PROGRESSION_MODE_STANDARD;
    ctx->trust_tier = config->trust_tier ? config->trust_tier : ONEHUNDO_TRUST_TIER_LOCAL;
    ctx->next_seq = 1U;

    if (config->ipc_endpoint_path && config->ipc_endpoint_path[0] != '\0') {
        win32_safe_strcpy(ctx->pipe_path, sizeof(ctx->pipe_path), config->ipc_endpoint_path);
    } else {
        win32_safe_strcpy(ctx->pipe_path, sizeof(ctx->pipe_path), "\\\\.\\pipe\\onehundo");
    }

    (void)win32_try_connect_and_hello(ctx, true);

    if (ctx->ingestion_plane == ONEHUNDO_PLANE_MEMORY_ARENA) {
        DWORD pid = GetCurrentProcessId();
        (void)snprintf(
            ctx->shm_name,
            sizeof(ctx->shm_name),
            "Local\\onehundo_arena_%lu",
            (unsigned long)pid
        );
        ctx->shm_name[sizeof(ctx->shm_name) - 1U] = '\0';
        swprintf(
            ctx->shm_name_w,
            sizeof(ctx->shm_name_w) / sizeof(ctx->shm_name_w[0]),
            L"Local\\onehundo_arena_%lu",
            (unsigned long)pid
        );
        ctx->shm_handle = CreateFileMappingW(
            INVALID_HANDLE_VALUE,
            NULL,
            PAGE_READWRITE,
            0,
            (DWORD)sizeof(onehundo_arena_shm_layout_t),
            ctx->shm_name_w
        );
        if (ctx->shm_handle != NULL) {
            ctx->shm_arena = (onehundo_arena_shm_layout_t *)MapViewOfFile(
                ctx->shm_handle,
                FILE_MAP_ALL_ACCESS,
                0,
                0,
                sizeof(onehundo_arena_shm_layout_t)
            );
            if (ctx->shm_arena) {
                memset(ctx->shm_arena, 0, sizeof(*ctx->shm_arena));
                ctx->shm_arena->magic = ONEHUNDO_WIRE_MAGIC;
                ctx->shm_arena->version = ONEHUNDO_WIRE_VERSION;
                ctx->shm_arena->slot_count = ONEHUNDO_RING_SLOT_COUNT;
                ctx->shm_arena->slot_capacity = ONEHUNDO_RING_SLOT_CAPACITY;
                for (i = 0U; i < ONEHUNDO_RING_SLOT_COUNT; ++i) {
                    ctx->shm_arena->slots[i].header.struct_size = (uint32_t)sizeof(onehundo_snapshot_slot_header_t);
                    ctx->shm_arena->slots[i].header.api_version = ONEHUNDO_API_VERSION;
                    ctx->shm_arena->slots[i].header.slot_index = i;
                    oh_atomic_u32_store_rel(&ctx->shm_arena->slots[i].header.slot_state, ONEHUNDO_SLOT_STATE_FREE);
                }
            }
        }
    }

    *out_ctx = ctx;
    return ONEHUNDO_OK;
}

void onehundo_shutdown(onehundo_context_t *ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->pipe_handle != INVALID_HANDLE_VALUE) {
        (void)win32_send_frame(ctx, ONEHUNDO_MSG_GOODBYE, 0U, NULL, 0U);
        win32_disconnect(ctx);
    }
    if (ctx->shm_arena) {
        UnmapViewOfFile(ctx->shm_arena);
        ctx->shm_arena = NULL;
    }
    if (ctx->shm_handle) {
        CloseHandle(ctx->shm_handle);
        ctx->shm_handle = NULL;
    }
    ctx->is_connected = 0U;
    free(ctx);
}

static int32_t win32_emit_event(
    onehundo_context_t *ctx,
    const char *event_type_str,
    const char *key,
    int64_t int_val,
    const char *str_val
) {
    char esc_game[256];
    char esc_prod[256];
    char esc_sess[128];
    char esc_key[256];
    char esc_str[1024];
    char payload[2560];
    int len;
    uint64_t seq;
    int32_t rc;

    if (!ctx || !key || key[0] == '\0') {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }

    if (!oh_json_escape_str(esc_game, sizeof(esc_game), ctx->canonical_game_id) ||
        !oh_json_escape_str(esc_prod, sizeof(esc_prod), ctx->producer_id) ||
        !oh_json_escape_str(esc_sess, sizeof(esc_sess), ctx->session_id) ||
        !oh_json_escape_str(esc_key, sizeof(esc_key), key) ||
        (str_val && !oh_json_escape_str(esc_str, sizeof(esc_str), str_val))) {
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }

    win32_poll_acks(ctx);
    seq = (uint64_t)InterlockedIncrement64((volatile LONG64 *)&ctx->next_seq) - 1ULL;
    InterlockedIncrement64((volatile LONG64 *)&ctx->events_emitted);

    if (str_val) {
        len = snprintf(
            payload,
            sizeof(payload),
            "{\"event_type\":\"%s\",\"canonical_game_id\":\"%s\",\"producer_id\":\"%s\","
            "\"session_id\":\"%s\",\"sequence_number\":%llu,\"key\":\"%s\",\"string_value\":\"%s\"}",
            event_type_str,
            esc_game,
            esc_prod,
            esc_sess,
            (unsigned long long)seq,
            esc_key,
            esc_str
        );
    } else {
        len = snprintf(
            payload,
            sizeof(payload),
            "{\"event_type\":\"%s\",\"canonical_game_id\":\"%s\",\"producer_id\":\"%s\","
            "\"session_id\":\"%s\",\"sequence_number\":%llu,\"key\":\"%s\",\"int_value\":%lld}",
            event_type_str,
            esc_game,
            esc_prod,
            esc_sess,
            (unsigned long long)seq,
            esc_key,
            (long long)int_val
        );
    }

    if (len < 0 || (size_t)len >= sizeof(payload)) {
        InterlockedIncrement64((volatile LONG64 *)&ctx->events_dropped);
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }
    if (ctx->pipe_handle == INVALID_HANDLE_VALUE || ctx->ring_count > 0U) {
        rc = win32_enqueue_offline(ctx, ONEHUNDO_MSG_EVENT_PUBLISH, seq, payload, (uint32_t)len);
        if (rc != ONEHUNDO_OK) {
            InterlockedIncrement64((volatile LONG64 *)&ctx->events_dropped);
        }
        return rc;
    }

    rc = win32_send_frame(ctx, ONEHUNDO_MSG_EVENT_PUBLISH, seq, payload, (uint32_t)len);
    if (rc != ONEHUNDO_OK) {
        int32_t qrc = win32_enqueue_offline(ctx, ONEHUNDO_MSG_EVENT_PUBLISH, seq, payload, (uint32_t)len);
        if (qrc != ONEHUNDO_OK) {
            InterlockedIncrement64((volatile LONG64 *)&ctx->events_dropped);
        }
        return qrc;
    }
    return ONEHUNDO_OK;
}

int32_t onehundo_stat_set(onehundo_context_t *ctx, const char *stat_key, int64_t value) {
    return win32_emit_event(ctx, "STAT_SET", stat_key, value, NULL);
}

int32_t onehundo_stat_inc(onehundo_context_t *ctx, const char *stat_key, int64_t delta) {
    return win32_emit_event(ctx, "STAT_INC", stat_key, delta, NULL);
}

int32_t onehundo_state_observe(onehundo_context_t *ctx, const char *state_key, const char *state_value) {
    if (!state_value) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    return win32_emit_event(ctx, "STATE_OBSERVE", state_key, 0, state_value);
}

int32_t onehundo_unlock_request(onehundo_context_t *ctx, const char *achievement_id) {
    return win32_emit_event(ctx, "UNLOCK_REQUEST", achievement_id, 1, NULL);
}

int32_t onehundo_arena_register_region(
    onehundo_context_t *ctx,
    const onehundo_region_descriptor_t *desc,
    size_t desc_size
) {
    char payload[512];
    int len;
    if (!ctx || !desc) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (desc_size != sizeof(onehundo_region_descriptor_t) ||
        desc->struct_size != sizeof(onehundo_region_descriptor_t)) {
        return ONEHUNDO_ERR_SIZE_MISMATCH;
    }

    ctx->saved_region = *desc;
    ctx->saved_region.region_name = NULL;
    ctx->has_arena_region = true;

    win32_poll_acks(ctx);
    if (ctx->pipe_handle == INVALID_HANDLE_VALUE) {
        return ONEHUNDO_ERR_NOT_CONNECTED;
    }

    len = win32_build_arena_register_json(ctx, desc, payload, sizeof(payload));
    if (len < 0) {
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }
    return win32_send_frame(ctx, ONEHUNDO_MSG_ARENA_REGISTER, 0U, payload, (uint32_t)len);
}

int32_t onehundo_arena_acquire_slot(
    onehundo_context_t *ctx,
    uint32_t *out_slot_index,
    void **out_buffer_ptr,
    size_t *out_max_size
) {
    uint32_t i;
    if (!ctx || !out_slot_index || !out_buffer_ptr || !out_max_size) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (!ctx->shm_arena) {
        return ONEHUNDO_ERR_UNSUPPORTED_PLANE;
    }
    for (i = 0U; i < ctx->shm_arena->slot_count; ++i) {
        uint32_t idx = (ctx->producer_slot_cursor + i) % ctx->shm_arena->slot_count;
        uint32_t expected = ONEHUNDO_SLOT_STATE_FREE;
        if (oh_atomic_u32_cas(&ctx->shm_arena->slots[idx].header.slot_state, &expected, ONEHUNDO_SLOT_STATE_WRITING)) {
            ctx->producer_slot_cursor = (idx + 1U) % ctx->shm_arena->slot_count;
            *out_slot_index = idx;
            *out_buffer_ptr = ctx->shm_arena->slots[idx].payload;
            *out_max_size = ctx->shm_arena->slot_capacity;
            return ONEHUNDO_OK;
        }
    }
    return ONEHUNDO_ERR_NO_FREE_SLOT;
}

int32_t onehundo_arena_publish_slot(
    onehundo_context_t *ctx,
    uint32_t slot_index,
    const onehundo_snapshot_slot_header_t *header
) {
    onehundo_arena_slot_t *slot;
    if (!ctx || !header) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (!ctx->shm_arena) {
        return ONEHUNDO_ERR_UNSUPPORTED_PLANE;
    }
    if (slot_index >= ctx->shm_arena->slot_count) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (header->struct_size != sizeof(onehundo_snapshot_slot_header_t)) {
        return ONEHUNDO_ERR_SIZE_MISMATCH;
    }
    slot = &ctx->shm_arena->slots[slot_index];
    if (oh_atomic_u32_load_acq(&slot->header.slot_state) != ONEHUNDO_SLOT_STATE_WRITING) {
        return ONEHUNDO_ERR_INVALID_STATE;
    }
    slot->header.sequence_number = header->sequence_number;
    slot->header.timestamp_nanos = header->timestamp_nanos;
    slot->header.lifecycle_signal = header->lifecycle_signal ? header->lifecycle_signal : ONEHUNDO_SIGNAL_NORMAL_FRAME;
    slot->header.frame_gap_count = header->frame_gap_count;
    slot->header.payload_size_bytes = header->payload_size_bytes;
    slot->header.crc32 = header->crc32;
    oh_atomic_u32_store_rel(&slot->header.slot_state, ONEHUNDO_SLOT_STATE_READY);
    InterlockedIncrement64((volatile LONG64 *)&ctx->frame_snapshots_published);
    return ONEHUNDO_OK;
}

int32_t onehundo_emit_lifecycle_signal(onehundo_context_t *ctx, uint32_t signal, uint32_t frame_gap_count) {
    char payload[128];
    int len;
    if (!ctx) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (signal < ONEHUNDO_SIGNAL_NORMAL_FRAME || signal > ONEHUNDO_SIGNAL_CHEAT_TOGGLE) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (signal == ONEHUNDO_SIGNAL_FRAME_GAP) {
        InterlockedAdd64((volatile LONG64 *)&ctx->frame_gaps_recorded, (LONG64)(frame_gap_count ? frame_gap_count : 1U));
    }
    /* CHEAT_TOGGLE also sets "cheat_toggle": daemons from before the signal existed act on it. */
    len = snprintf(
        payload,
        sizeof(payload),
        "{\"signal\":%u,\"frame_gap_count\":%u%s}",
        (unsigned)signal,
        (unsigned)frame_gap_count,
        (signal == ONEHUNDO_SIGNAL_CHEAT_TOGGLE) ? ",\"cheat_toggle\":true" : ""
    );
    if (len < 0 || (size_t)len >= sizeof(payload)) {
        return ONEHUNDO_ERR_BUFFER_TOO_SMALL;
    }
    win32_poll_acks(ctx);
    if (ctx->pipe_handle == INVALID_HANDLE_VALUE || ctx->ring_count > 0U) {
        return win32_enqueue_offline(ctx, ONEHUNDO_MSG_LIFECYCLE_SIGNAL, 0U, payload, (uint32_t)len);
    }
    {
        int32_t rc = win32_send_frame(ctx, ONEHUNDO_MSG_LIFECYCLE_SIGNAL, 0U, payload, (uint32_t)len);
        if (rc != ONEHUNDO_OK) {
            return win32_enqueue_offline(ctx, ONEHUNDO_MSG_LIFECYCLE_SIGNAL, 0U, payload, (uint32_t)len);
        }
        return ONEHUNDO_OK;
    }
}

int32_t onehundo_get_diagnostics(const onehundo_context_t *ctx, onehundo_diagnostics_t *out_diag, size_t diag_size) {
    if (!ctx || !out_diag) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (diag_size != sizeof(onehundo_diagnostics_t) ||
        out_diag->struct_size != sizeof(onehundo_diagnostics_t)) {
        return ONEHUNDO_ERR_SIZE_MISMATCH;
    }
    win32_poll_acks((onehundo_context_t *)ctx);
    out_diag->api_version = ONEHUNDO_API_VERSION;
    out_diag->events_emitted = ctx->events_emitted;
    out_diag->events_acked = ctx->events_acked;
    out_diag->events_dropped = ctx->events_dropped;
    out_diag->frame_snapshots_published = ctx->frame_snapshots_published;
    out_diag->frame_gaps_recorded = ctx->frame_gaps_recorded;
    out_diag->last_sequence_number = (ctx->next_seq > 1U) ? (ctx->next_seq - 1U) : 0U;
    out_diag->is_connected = ctx->is_connected;
    out_diag->pending_queue_depth = (ctx->events_emitted >= ctx->events_acked) ? (uint32_t)(ctx->events_emitted - ctx->events_acked) : 0U;
    return ONEHUNDO_OK;
}

const char *onehundo_strerror(int32_t error_code) {
    switch (error_code) {
        case ONEHUNDO_OK:                       return "Success";
        case ONEHUNDO_ERR_INVALID_ARGUMENT:     return "Invalid argument";
        case ONEHUNDO_ERR_UNSUPPORTED_VERSION:  return "Unsupported API version";
        case ONEHUNDO_ERR_BUFFER_TOO_SMALL:     return "Buffer too small";
        case ONEHUNDO_ERR_QUEUE_FULL:           return "Event queue full";
        case ONEHUNDO_ERR_NOT_CONNECTED:        return "Daemon not connected";
        case ONEHUNDO_ERR_INVALID_STATE:        return "Invalid state transition";
        case ONEHUNDO_ERR_UNSUPPORTED_PLANE:    return "Unsupported ingestion plane";
        case ONEHUNDO_ERR_NO_FREE_SLOT:         return "No free arena snapshot slot";
        case ONEHUNDO_ERR_TRANSPORT_FAILURE:    return "IPC transport failure";
        case ONEHUNDO_ERR_SIZE_MISMATCH:        return "Struct size ABI mismatch";
        default:                                return "Unknown error";
    }
}

const char *onehundo_version_string(void) {
    return "0.1.0";
}

#else
/* Non-Windows translation unit anchor so -pedantic compiles cleanly */
typedef int onehundo_win32_stub_translation_unit_t;
#endif /* _WIN32 */

int32_t onehundo_arena_get_requested_regions(
    onehundo_context_t *ctx,
    onehundo_requested_region_t *out,
    size_t entry_size,
    uint32_t capacity,
    uint32_t *out_count
) {
    if (!ctx || !out_count) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    win32_poll_acks(ctx);
    return oh_copy_requested_regions(&ctx->requested_regions, out, entry_size, capacity, out_count);
}
