/* Siu dynamic string buffer. Any growth failure sets sb->oom and returns false; it never silently truncates. */
#ifndef SIU_STRBUF_H
#define SIU_STRBUF_H

#include <stddef.h>
#include <stdbool.h>

typedef struct StrBuf {
    char  *data;   /* always NUL-terminated (len < cap) */
    size_t len;
    size_t cap;
    bool   oom;    /* once true, all subsequent appends fail */
} StrBuf;

void sb_init(StrBuf *sb);
void sb_reset(StrBuf *sb);
void sb_free(StrBuf *sb);

bool sb_reserve(StrBuf *sb, size_t extra);
bool sb_append(StrBuf *sb, const char *s);
bool sb_append_len(StrBuf *sb, const char *s, size_t n);
bool sb_appendc(StrBuf *sb, char c);
bool sb_appendf(StrBuf *sb, const char *fmt, ...);

const char *sb_cstr(const StrBuf *sb);      /* empty buffer returns "", never NULL */
char       *sb_take(StrBuf *sb);            /* transfers ownership; caller frees; returns NULL on failure */

#endif /* SIU_STRBUF_H */
