/**
 * @file onehundo_internal.h
 * @brief Internal wire framing, atomic handoff, and test-sink definitions for reference transports.
 *
 * NOT part of the public ABI (must remain in reference/c/, never in include/).
 */

#ifndef ONEHUNDO_INTERNAL_H
#define ONEHUNDO_INTERNAL_H

#include "onehundo/onehundo.h"

#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/* Wire Framing (24-byte 64-bit aligned header)                              */
/* ========================================================================= */

#define ONEHUNDO_WIRE_VERSION 1U

typedef enum onehundo_wire_msg_type {
    ONEHUNDO_MSG_HELLO            = 0x0001U,
    ONEHUNDO_MSG_HELLO_ACK        = 0x0002U,
    ONEHUNDO_MSG_ARENA_REGISTER   = 0x0003U,
    ONEHUNDO_MSG_ARENA_ACK        = 0x0004U,
    ONEHUNDO_MSG_EVENT_PUBLISH    = 0x0010U,
    ONEHUNDO_MSG_EVENT_ACK        = 0x0011U,
    ONEHUNDO_MSG_LIFECYCLE_SIGNAL = 0x0020U,
    ONEHUNDO_MSG_GOODBYE          = 0x00FFU
} onehundo_wire_msg_type_t;

typedef struct onehundo_wire_header {
    uint32_t magic;           /**< ONEHUNDO_WIRE_MAGIC (0x31303048) */
    uint16_t version;         /**< ONEHUNDO_WIRE_VERSION (1) */
    uint16_t msg_type;        /**< onehundo_wire_msg_type_t */
    uint32_t flags;           /**< Reserved flags (0) */
    uint32_t payload_length;  /**< Payload byte count following header */
    uint64_t sequence_number; /**< Monotonic sequence number */
} onehundo_wire_header_t;

/* ========================================================================= */
/* Portable Release/Acquire Atomic Helpers                                   */
/* ========================================================================= */

#if defined(_MSC_VER)
#include <intrin.h>
static __inline uint32_t oh_atomic_u32_load_acq(const volatile uint32_t *ptr) {
    uint32_t v = *ptr;
    _ReadWriteBarrier();
    return v;
}
static __inline void oh_atomic_u32_store_rel(volatile uint32_t *ptr, uint32_t val) {
    _ReadWriteBarrier();
    *ptr = val;
}
static __inline bool oh_atomic_u32_cas(volatile uint32_t *ptr, uint32_t *expected, uint32_t desired) {
    long prev = _InterlockedCompareExchange((volatile long *)ptr, (long)desired, (long)*expected);
    if ((uint32_t)prev == *expected) {
        return true;
    }
    *expected = (uint32_t)prev;
    return false;
}
static __inline uint64_t oh_atomic_u64_load_acq(const volatile uint64_t *ptr) {
    return (uint64_t)_InterlockedCompareExchange64((volatile __int64 *)ptr, 0, 0);
}
static __inline void oh_atomic_u64_store_rel(volatile uint64_t *ptr, uint64_t val) {
    (void)_InterlockedExchange64((volatile __int64 *)ptr, (__int64)val);
}
static __inline uint64_t oh_atomic_u64_fetch_add(volatile uint64_t *ptr, uint64_t delta) {
    return (uint64_t)_InterlockedExchangeAdd64((volatile __int64 *)ptr, (__int64)delta);
}
#elif defined(__GNUC__) || defined(__clang__)
static inline uint32_t oh_atomic_u32_load_acq(const volatile uint32_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}
static inline void oh_atomic_u32_store_rel(volatile uint32_t *ptr, uint32_t val) {
    __atomic_store_n(ptr, val, __ATOMIC_RELEASE);
}
static inline bool oh_atomic_u32_cas(volatile uint32_t *ptr, uint32_t *expected, uint32_t desired) {
    return __atomic_compare_exchange_n(
        ptr, expected, desired, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
    );
}
static inline uint64_t oh_atomic_u64_load_acq(const volatile uint64_t *ptr) {
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}
static inline void oh_atomic_u64_store_rel(volatile uint64_t *ptr, uint64_t val) {
    __atomic_store_n(ptr, val, __ATOMIC_RELEASE);
}
static inline uint64_t oh_atomic_u64_fetch_add(volatile uint64_t *ptr, uint64_t delta) {
    return __atomic_fetch_add(ptr, delta, __ATOMIC_ACQ_REL);
}
#else
#error "Unsupported compiler for atomic primitives in reference implementation"
#endif

/* ========================================================================= */
/* Client Config Check (shared by every reference transport)                 */
/* ========================================================================= */

#define ONEHUNDO_ROM_HASH_MIN_LEN 16U  /* xxhash64 */
#define ONEHUNDO_ROM_HASH_MAX_LEN 128U /* SHA-512 */

/*
 * Checks a config passed to onehundo_init. Accepts the full size and the pre-rom_hash size
 * (ONEHUNDO_CLIENT_CONFIG_SIZE_V0, whose rom_hash reads as NULL). rom_hash, when set, is 16-128
 * hex digits; with it, canonical_game_id may be NULL or empty (ADR-007). producer_id is always
 * required. On success *out_rom_hash is the hash or NULL.
 */
#if defined(_MSC_VER)
#define OH_STATIC_INLINE static __inline
#else
#define OH_STATIC_INLINE static inline
#endif

OH_STATIC_INLINE int32_t oh_check_client_config(
    const onehundo_client_config_t *config,
    size_t config_size,
    const char **out_rom_hash
) {
    const char *rom_hash = NULL;
    size_t n = 0U;

    *out_rom_hash = NULL;
    if (config_size != sizeof(onehundo_client_config_t) &&
        config_size != ONEHUNDO_CLIENT_CONFIG_SIZE_V0) {
        return ONEHUNDO_ERR_SIZE_MISMATCH;
    }
    if ((size_t)config->struct_size != config_size) {
        return ONEHUNDO_ERR_SIZE_MISMATCH;
    }
    if ((config->api_version >> 16) != ONEHUNDO_API_VERSION_MAJOR) {
        return ONEHUNDO_ERR_UNSUPPORTED_VERSION;
    }
    if (config_size == sizeof(onehundo_client_config_t) &&
        config->rom_hash && config->rom_hash[0] != '\0') {
        rom_hash = config->rom_hash;
        for (n = 0U; rom_hash[n] != '\0'; n++) {
            char c = rom_hash[n];
            if (n >= ONEHUNDO_ROM_HASH_MAX_LEN ||
                !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                return ONEHUNDO_ERR_INVALID_ARGUMENT;
            }
        }
        if (n < ONEHUNDO_ROM_HASH_MIN_LEN) {
            return ONEHUNDO_ERR_INVALID_ARGUMENT;
        }
    }
    if (!config->producer_id || config->producer_id[0] == '\0') {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    if (!rom_hash && (!config->canonical_game_id || config->canonical_game_id[0] == '\0')) {
        return ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    *out_rom_hash = rom_hash;
    return ONEHUNDO_OK;
}

/* ========================================================================= */
/* Arena Ring Configuration                                                  */
/* ========================================================================= */

#define ONEHUNDO_RING_SLOT_COUNT    4U
#define ONEHUNDO_RING_SLOT_CAPACITY (64U * 1024U)
#define ONEHUNDO_STUB_EVENT_CAP     1024U
#define ONEHUNDO_MAX_REGIONS        32U

/* ========================================================================= */
/* Requested Regions (HELLO_ACK "memory_regions", ADR-007)                   */
/* ========================================================================= */

typedef struct oh_requested_regions {
    uint32_t count;
    struct {
        uint32_t region_id;
        uint64_t guest_base_address;
        uint64_t size_bytes;
        uint64_t offset_in_payload;
    } items[ONEHUNDO_MAX_REGIONS];
} oh_requested_regions_t;

/* Pointer just past `key` inside [begin, end), or NULL. Objects hold no nested braces. */
OH_STATIC_INLINE const char *oh_find_key(const char *begin, const char *end, const char *key) {
    const char *p = strstr(begin, key);
    if (!p || p >= end) {
        return NULL;
    }
    return p + strlen(key);
}

/*
 * Parses HELLO_ACK's "memory_regions":[{"region_id":N,"guest_base_address":"0x..",
 * "size_bytes":N,"offset_in_payload":N},...] (any key order) from a NUL-terminated payload.
 * No list, or an entry missing a field or with size 0, leaves that entry out; at most
 * ONEHUNDO_MAX_REGIONS entries are kept.
 */
OH_STATIC_INLINE void oh_parse_requested_regions(const char *json, oh_requested_regions_t *out) {
    const char *p;
    const char *list_key = "\"memory_regions\":[";

    out->count = 0U;
    p = strstr(json, list_key);
    if (!p) {
        return;
    }
    p += strlen(list_key);
    while (out->count < ONEHUNDO_MAX_REGIONS) {
        const char *ob = strchr(p, '{');
        const char *close = strchr(p, ']');
        const char *oe;
        const char *v_id;
        const char *v_base;
        const char *v_size;
        const char *v_off;
        char *num_end = NULL;
        unsigned long long id;
        unsigned long long base;
        unsigned long long size;
        unsigned long long off;

        if (!ob || (close && close < ob)) {
            break;
        }
        oe = strchr(ob, '}');
        if (!oe) {
            break;
        }
        v_id = oh_find_key(ob, oe, "\"region_id\":");
        v_base = oh_find_key(ob, oe, "\"guest_base_address\":\"");
        v_size = oh_find_key(ob, oe, "\"size_bytes\":");
        v_off = oh_find_key(ob, oe, "\"offset_in_payload\":");
        p = oe + 1;
        if (!v_id || !v_base || !v_size || !v_off) {
            continue;
        }
        id = strtoull(v_id, &num_end, 10);
        if (num_end == v_id || num_end > oe || id > 0xFFFFFFFFULL) {
            continue;
        }
        base = strtoull(v_base, &num_end, 16);
        if (num_end == v_base || num_end > oe || *num_end != '"') {
            continue;
        }
        size = strtoull(v_size, &num_end, 10);
        if (num_end == v_size || num_end > oe || size == 0ULL) {
            continue;
        }
        off = strtoull(v_off, &num_end, 10);
        if (num_end == v_off || num_end > oe) {
            continue;
        }
        out->items[out->count].region_id = (uint32_t)id;
        out->items[out->count].guest_base_address = (uint64_t)base;
        out->items[out->count].size_bytes = (uint64_t)size;
        out->items[out->count].offset_in_payload = (uint64_t)off;
        out->count++;
    }
}

/* Shared body of onehundo_arena_get_requested_regions once acks are read. */
OH_STATIC_INLINE int32_t oh_copy_requested_regions(
    const oh_requested_regions_t *have,
    onehundo_requested_region_t *out,
    size_t entry_size,
    uint32_t capacity,
    uint32_t *out_count
) {
    uint32_t i;
    if (entry_size != sizeof(onehundo_requested_region_t) || (!out && capacity > 0U)) {
        return (entry_size != sizeof(onehundo_requested_region_t)) ? ONEHUNDO_ERR_SIZE_MISMATCH
                                                                   : ONEHUNDO_ERR_INVALID_ARGUMENT;
    }
    *out_count = have->count;
    for (i = 0U; i < have->count && i < capacity; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        out[i].struct_size = (uint32_t)sizeof(onehundo_requested_region_t);
        out[i].api_version = ONEHUNDO_API_VERSION;
        out[i].region_id = have->items[i].region_id;
        out[i].guest_base_address = have->items[i].guest_base_address;
        out[i].size_bytes = have->items[i].size_bytes;
        out[i].offset_in_payload = have->items[i].offset_in_payload;
    }
    return (have->count > capacity) ? ONEHUNDO_ERR_BUFFER_TOO_SMALL : ONEHUNDO_OK;
}

typedef struct onehundo_arena_slot {
    onehundo_snapshot_slot_header_t header;
    uint8_t payload[ONEHUNDO_RING_SLOT_CAPACITY];
} onehundo_arena_slot_t;

typedef struct onehundo_arena_shm_layout {
    uint32_t magic;
    uint32_t version;
    uint32_t slot_count;
    uint32_t slot_capacity;
    onehundo_arena_slot_t slots[ONEHUNDO_RING_SLOT_COUNT];
} onehundo_arena_shm_layout_t;

/* ========================================================================= */
/* Stub Inspection & Mock Consumer API (for Headless / TSan Unit Tests)      */
/* ========================================================================= */

typedef struct onehundo_captured_event {
    uint32_t event_type;
    uint32_t progression_mode;
    uint32_t trust_tier;
    uint32_t evidence_class;
    uint64_t sequence_number;
    uint64_t timestamp_nanos;
    char producer_id[128];
    char session_id[64];
    char idempotency_key[256];
    char key[128];
    int64_t int_value;
    double float_value;
    char string_value[256];
    bool acked;
} onehundo_captured_event_t;

/**
 * Inspect the next unconsumed semantic event from the stub sink without blocking.
 * Returns true if an event was copied out, false if queue empty.
 */
bool onehundo_stub_pop_event(
    onehundo_context_t *ctx,
    onehundo_captured_event_t *out_event
);

/**
 * Simulate daemon EVENT_ACK after durable storage commit (Commit-Before-Ack).
 */
int32_t onehundo_stub_ack_event(
    onehundo_context_t *ctx,
    uint64_t sequence_number
);

/**
 * Consumer side of Plane A slot handoff: finds a READY slot, transitions
 * READY -> READING via CAS, and returns its index and header.
 */
int32_t onehundo_stub_consumer_acquire_ready_slot(
    onehundo_context_t *ctx,
    uint32_t *out_slot_index,
    onehundo_snapshot_slot_header_t *out_header,
    const void **out_payload_ptr
);

/**
 * Consumer side completion: transitions READING -> FREE with release store.
 */
int32_t onehundo_stub_consumer_release_slot(
    onehundo_context_t *ctx,
    uint32_t slot_index
);

#ifdef __cplusplus
}
#endif

#endif /* ONEHUNDO_INTERNAL_H */
