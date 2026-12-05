/**
 * @file onehundo_json_fmt.h
 * @brief Dependency-free ISO C99 RFC 8259 JSON string escaping helpers.
 */

#ifndef ONEHUNDO_JSON_FMT_H
#define ONEHUNDO_JSON_FMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#if defined(_MSC_VER) && !defined(__cplusplus)
#define OH_JSON_INLINE static __inline
#else
#define OH_JSON_INLINE static inline
#endif

/**
 * Escapes `src` as a valid JSON string content (without surrounding quotes) into `dst`.
 * Escapes `"`, `\`, and all ASCII control characters 0x00..0x1F per RFC 8259 section 7.
 * Returns true if the entire escaped string fit in `dst_cap` (with NUL terminator).
 */
OH_JSON_INLINE bool oh_json_escape_str(char *dst, size_t dst_cap, const char *src) {
    size_t out = 0U;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    if (!dst || dst_cap == 0U) {
        return false;
    }
    while (*p != '\0') {
        unsigned char c = *p++;
        if (c == '"' || c == '\\') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c == '\b') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = 'b';
        } else if (c == '\f') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = 'f';
        } else if (c == '\n') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = 'n';
        } else if (c == '\r') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = 'r';
        } else if (c == '\t') {
            if (out + 2U >= dst_cap) {
                return false;
            }
            dst[out++] = '\\';
            dst[out++] = 't';
        } else if (c < 0x20U) {
            int written;
            if (out + 6U >= dst_cap) {
                return false;
            }
            written = snprintf(dst + out, dst_cap - out, "\\u%04x", (unsigned int)c);
            if (written != 6) {
                return false;
            }
            out += 6U;
        } else {
            if (out + 1U >= dst_cap) {
                return false;
            }
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
    return true;
}

#endif /* ONEHUNDO_JSON_FMT_H */
