/**
 * @file onehundo_uuid.h
 * @brief Dependency-free ISO C99 RFC 4122 UUID v4 helpers for the reference transports.
 *
 * NOT part of the public ABI (must remain in reference/c/, never in include/).
 *
 * When onehundo_client_config_t.session_id is NULL or empty, each reference transport generates
 * a fresh session ID: 16 bytes from the OS CSPRNG (transport-specific), then oh_uuid_v4_format().
 * If the CSPRNG fails, oh_uuid_fallback_fill() mixes caller-supplied entropy (high-resolution
 * clocks, process ID, context address) with a per-process call counter through SplitMix64. The
 * fallback is unique per call within a process and very likely unique across runs, but it is not
 * cryptographically random; it only exists so a session ID is never a constant.
 */

#ifndef ONEHUNDO_UUID_H
#define ONEHUNDO_UUID_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER) && !defined(__cplusplus)
#define OH_UUID_INLINE static __inline
#else
#define OH_UUID_INLINE static inline
#endif

/** Length of a formatted UUID including its NUL terminator. */
#define OH_UUID_STR_LEN 37U

OH_UUID_INLINE uint64_t oh_uuid_splitmix64(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/**
 * Non-constant fallback when the OS CSPRNG is unavailable. `a`, `b` and `c` should be distinct
 * entropy sources (e.g. wall-clock ns, monotonic ns, process ID ^ context address).
 */
OH_UUID_INLINE void oh_uuid_fallback_fill(unsigned char out[16], uint64_t a, uint64_t b, uint64_t c) {
    static uint64_t counter = 0U; /* best effort: distinct per call within this translation unit */
    uint64_t state;
    uint64_t w0;
    uint64_t w1;
    size_t i;

    counter++;
    state = a ^ 0xA0761D6478BD642FULL;
    state ^= oh_uuid_splitmix64(&state) ^ b;
    state ^= oh_uuid_splitmix64(&state) ^ c;
    state ^= oh_uuid_splitmix64(&state) ^ counter;
    w0 = oh_uuid_splitmix64(&state);
    w1 = oh_uuid_splitmix64(&state);
    for (i = 0U; i < 8U; ++i) {
        out[i] = (unsigned char)(w0 >> (8U * i));
        out[8U + i] = (unsigned char)(w1 >> (8U * i));
    }
}

/**
 * Set the RFC 4122 version (4) and variant (10xx) bits of `bytes`, then write the lowercase
 * `xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx` form (36 characters + NUL) into `out`.
 */
OH_UUID_INLINE void oh_uuid_v4_format(unsigned char bytes[16], char out[OH_UUID_STR_LEN]) {
    static const char hex[] = "0123456789abcdef";
    size_t i;
    size_t o = 0U;

    bytes[6] = (unsigned char)((bytes[6] & 0x0FU) | 0x40U);
    bytes[8] = (unsigned char)((bytes[8] & 0x3FU) | 0x80U);
    for (i = 0U; i < 16U; ++i) {
        if (i == 4U || i == 6U || i == 8U || i == 10U) {
            out[o++] = '-';
        }
        out[o++] = hex[(bytes[i] >> 4) & 0x0FU];
        out[o++] = hex[bytes[i] & 0x0FU];
    }
    out[o] = '\0';
}

#endif /* ONEHUNDO_UUID_H */
