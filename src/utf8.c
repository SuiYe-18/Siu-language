/* Siu UTF-8 infrastructure (docs/07 sec 5).
 * Strict UTF-8: rejects overlong encodings, surrogate range U+D800..U+DFFF, and > U+10FFFF.
 */
#include "utf8.h"

#include <stdlib.h>
#include <string.h>

/* Check whether a code point is valid (not a surrogate, within Unicode range) */
static bool cp_valid(uint32_t cp) {
    if (cp > 0x10FFFFu) {
        return false;
    }
    if (cp >= 0xD800u && cp <= 0xDFFFu) {
        return false;
    }
    return true;
}

/* Strictly validate the whole UTF-8 run. Returns 0 if valid; otherwise returns the offset of the first invalid byte (0-based). */
size_t utf8_validate(const unsigned char *buf, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = buf[i];
        if (c <= 0x7Fu) {
            i++;
            continue;
        }
        size_t need;
        unsigned int min_cp;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF) {
            need = 2;
            min_cp = 0x80;
            cp = (uint32_t)(c & 0x1Fu);
        } else if (c == 0xE0) {
            need = 3;
            min_cp = 0x800;
            cp = (uint32_t)(c & 0x0Fu);
        } else if (c >= 0xE1 && c <= 0xEC) {
            need = 3;
            min_cp = 0x800;
            cp = (uint32_t)(c & 0x0Fu);
        } else if (c >= 0xED && c <= 0xEF) {
            need = 3;
            min_cp = 0x800;
            cp = (uint32_t)(c & 0x0Fu);
            /* after 0xED, 0x80..0x9F keeps it outside the surrogate range */
            if (c == 0xED) {
                if (i + 1 >= len) return i;
                unsigned char c2 = buf[i + 1];
                if (c2 < 0x80 || c2 > 0x9F) return i;
            }
        } else if (c == 0xF0) {
            need = 4;
            min_cp = 0x10000;
            cp = (uint32_t)(c & 0x07u);
        } else if (c >= 0xF1 && c <= 0xF3) {
            need = 4;
            min_cp = 0x10000;
            cp = (uint32_t)(c & 0x07u);
        } else if (c == 0xF4) {
            need = 4;
            min_cp = 0x10000;
            cp = (uint32_t)(c & 0x07u);
            /* after 0xF4, 0x80..0x8F keeps it <= U+10FFFF */
            if (i + 1 >= len) return i;
            unsigned char c2 = buf[i + 1];
            if (c2 < 0x80 || c2 > 0x8F) return i;
        } else {
            /* 0xC0/0xC1 are overlong; 0xF5..0xFF are illegal */
            return i;
        }

        if (i + need > len) {
            return i;
        }
        /* Read the continuation bytes */
        for (size_t k = 1; k < need; k++) {
            unsigned char cc = buf[i + k];
            if (cc < 0x80 || cc > 0xBF) {
                return i;
            }
            cp = (cp << 6) | (uint32_t)(cc & 0x3Fu);
        }
        if (cp < min_cp) {
            return i; /* overlong encoding */
        }
        if (!cp_valid(cp)) {
            return i;
        }
        i += need;
    }
    return 0;
}

/* Count the number of code points (input must be already-valid UTF-8) */
size_t utf8_count_cp(const char *s, size_t len_bytes) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = 0;
    for (size_t i = 0; i < len_bytes; i++) {
        if ((p[i] & 0xC0u) != 0x80u) {
            n++;
        }
    }
    return n;
}

/* Decode the code point at at; on success write *cp and *next. Out of bounds / illegal returns false. */
bool utf8_decode_at(const char *s, size_t len, size_t at, uint32_t *cp, size_t *next) {
    const unsigned char *p = (const unsigned char *)s;
    if (at >= len) {
        return false;
    }
    unsigned char c = p[at];
    size_t need;
    if (c <= 0x7Fu) {
        need = 1;
        if (cp) *cp = c;
        if (next) *next = at + 1;
        return true;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        need = 2;
    } else if (c >= 0xE0 && c <= 0xEF) {
        need = 3;
    } else if (c >= 0xF0 && c <= 0xF4) {
        need = 4;
    } else {
        return false;
    }
    if (at + need > len) {
        return false;
    }
    uint32_t v;
    switch (need) {
        case 2: v = (uint32_t)(c & 0x1Fu); break;
        case 3: v = (uint32_t)(c & 0x0Fu); break;
        default: v = (uint32_t)(c & 0x07u); break;
    }
    for (size_t k = 1; k < need; k++) {
        unsigned char cc = p[at + k];
        if (cc < 0x80 || cc > 0xBF) {
            return false;
        }
        v = (v << 6) | (uint32_t)(cc & 0x3Fu);
    }
    if (!cp_valid(v)) {
        return false;
    }
    if (cp) *cp = v;
    if (next) *next = at + need;
    return true;
}

/* Encode a code point as UTF-8; returns a malloc'd NUL-terminated buffer, *out_len is the byte count. */
char *utf8_encode_cp(uint32_t cp, size_t *out_len) {
    char *buf = (char *)malloc(5);
    if (buf == NULL) {
        return NULL;
    }
    size_t n = utf8_write_cp(buf, cp);
    if (n == 0) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (out_len) {
        *out_len = n;
    }
    return buf;
}

/* Byte offset of the cp_index-th code point; returns len_bytes when cp_index equals the total code point count. Out of bounds -1. */
size_t utf8_byte_of_cp(const char *s, size_t len_bytes, size_t cp_index) {
    const unsigned char *p = (const unsigned char *)s;
    size_t seen = 0;
    for (size_t i = 0; i <= len_bytes; ) {
        if (seen == cp_index) {
            return i;
        }
        if (i == len_bytes) {
            break;
        }
        unsigned char c = p[i];
        size_t step;
        if (c <= 0x7Fu) {
            step = 1;
        } else if (c >= 0xC2 && c <= 0xDF) {
            step = 2;
        } else if (c >= 0xE0 && c <= 0xEF) {
            step = 3;
        } else if (c >= 0xF0 && c <= 0xF4) {
            step = 4;
        } else {
            return (size_t)-1;
        }
        i += step;
        seen++;
    }
    return (size_t)-1;
}

/* Append a code point to the buffer (no allocation); returns the number of bytes written; illegal code point returns 0. */
size_t utf8_write_cp(char *dst, uint32_t cp) {
    if (!cp_valid(cp)) {
        return 0;
    }
    if (cp <= 0x7Fu) {
        dst[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        dst[0] = (char)(0xE0u | (cp >> 12));
        dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    dst[0] = (char)(0xF0u | (cp >> 18));
    dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    dst[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}
