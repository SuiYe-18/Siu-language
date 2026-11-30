/* Siu 动态字符串缓冲。任何扩容失败都置 sb->oom 并返回 false，绝不静默截断。 */
#ifndef SIU_STRBUF_H
#define SIU_STRBUF_H

#include <stddef.h>
#include <stdbool.h>

typedef struct StrBuf {
    char  *data;   /* 始终 NUL 结尾（len < cap） */
    size_t len;
    size_t cap;
    bool   oom;    /* 一旦为 true，后续追加全部失败 */
} StrBuf;

void sb_init(StrBuf *sb);
void sb_reset(StrBuf *sb);
void sb_free(StrBuf *sb);

bool sb_reserve(StrBuf *sb, size_t extra);
bool sb_append(StrBuf *sb, const char *s);
bool sb_append_len(StrBuf *sb, const char *s, size_t n);
bool sb_appendc(StrBuf *sb, char c);
bool sb_appendf(StrBuf *sb, const char *fmt, ...);

const char *sb_cstr(const StrBuf *sb);      /* 空缓冲返回 ""，永不 NULL */
char       *sb_take(StrBuf *sb);            /* 转移所有权，调用方 free；失败返回 NULL */

#endif /* SIU_STRBUF_H */
