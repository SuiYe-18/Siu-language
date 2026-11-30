/* Siu UTF-8 基础设施（docs/07 §5）。
 * 严格 UTF-8：拒绝过长编码、代理区 U+D800..U+DFFF、> U+10FFFF。
 */
#include "utf8.h"

#include <stdlib.h>
#include <string.h>

/* 判断一个码点是否合法（非代理、在 Unicode 范围内） */
static bool cp_valid(uint32_t cp) {
    if (cp > 0x10FFFFu) {
        return false;
    }
    if (cp >= 0xD800u && cp <= 0xDFFFu) {
        return false;
    }
    return true;
}

/* 严格校验整段 UTF-8。返回 0 表示合法；否则返回首个非法字节偏移（0 基）。 */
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
            /* 0xED 后接 0x80..0x9F 才能落在代理区之外 */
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
            /* 0xF4 后接 0x80..0x8F 才能 <= U+10FFFF */
            if (i + 1 >= len) return i;
            unsigned char c2 = buf[i + 1];
            if (c2 < 0x80 || c2 > 0x8F) return i;
        } else {
            /* 0xC0/0xC1 过长，0xF5..0xFF 非法 */
            return i;
        }

        if (i + need > len) {
            return i;
        }
        /* 读后续字节 */
        for (size_t k = 1; k < need; k++) {
            unsigned char cc = buf[i + k];
            if (cc < 0x80 || cc > 0xBF) {
                return i;
            }
            cp = (cp << 6) | (uint32_t)(cc & 0x3Fu);
        }
        if (cp < min_cp) {
            return i; /* 过长编码 */
        }
        if (!cp_valid(cp)) {
            return i;
        }
        i += need;
    }
    return 0;
}

/* 统计码点数量（输入必须是已验证合法的 UTF-8） */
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

/* 解码 at 处的码点；成功写 *cp 与 *next。越界/非法返回 false。 */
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

/* 把码点编码为 UTF-8；返回 malloc 的 NUL 结尾缓冲区，*out_len 为字节数。 */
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

/* 第 cp_index 个码点的字节偏移；cp_index == 码点总数时返回 len_bytes。越界 -1。 */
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

/* 把码点拼进缓冲区（追加，不分配）；返回写入字节数；非法码点返回 0。 */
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
