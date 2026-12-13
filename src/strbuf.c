/* Siu dynamic string buffer. On growth failure sets sb->oom and returns false; it never silently truncates. */
#include "strbuf.h"

#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    sb->oom = false;
}

void sb_reset(StrBuf *sb) {
    sb->len = 0;
    if (sb->data != NULL) {
        sb->data[0] = '\0';
    }
}

void sb_free(StrBuf *sb) {
    if (sb == NULL) {
        return;
    }
    siu_free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

bool sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->oom) {
        return false;
    }
    size_t need = sb->len + extra + 1; /* +1 for the NUL terminator */
    if (need <= sb->cap) {
        return true;
    }
    size_t ncap = sb->cap == 0 ? 16 : sb->cap;
    while (ncap < need) {
        size_t bigger = ncap * 2;
        if (bigger < ncap) { /* overflow */
            sb->oom = true;
            return false;
        }
        ncap = bigger;
    }
    char *nd = (char *)siu_realloc(sb->data, ncap);
    if (nd == NULL) {
        sb->oom = true;
        return false;
    }
    sb->data = nd;
    sb->cap = ncap;
    return true;
}

bool sb_append_len(StrBuf *sb, const char *s, size_t n) {
    if (n == 0) {
        return !sb->oom;
    }
    if (!sb_reserve(sb, n)) {
        return false;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

bool sb_append(StrBuf *sb, const char *s) {
    if (s == NULL) {
        return !sb->oom;
    }
    return sb_append_len(sb, s, strlen(s));
}

bool sb_appendc(StrBuf *sb, char c) {
    return sb_append_len(sb, &c, 1);
}

bool sb_appendf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (needed < 0) {
        va_end(ap2);
        sb->oom = true;
        return false;
    }
    if (!sb_reserve(sb, (size_t)needed)) {
        va_end(ap2);
        return false;
    }
    int w = vsnprintf(sb->data + sb->len, needed + 1, fmt, ap2);
    va_end(ap2);
    if (w < 0 || (size_t)w != (size_t)needed) {
        sb->oom = true;
        return false;
    }
    sb->len += (size_t)w;
    sb->data[sb->len] = '\0';
    return true;
}

const char *sb_cstr(const StrBuf *sb) {
    if (sb->data != NULL) {
        return sb->data;
    }
    return "";
}

char *sb_take(StrBuf *sb) {
    if (sb->oom) {
        return NULL;
    }
    if (sb->data == NULL) {
        char *r = (char *)siu_malloc(1);
        if (r == NULL) {
            sb->oom = true;
            return NULL;
        }
        r[0] = '\0';
        return r;
    }
    char *r = sb->data;
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    return r;
}
