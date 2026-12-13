/* mod_str.c - str module (docs/04 §4, doc_row 33..50, 18 functions; also doc_row 145/146 = ord/chr).
 *
 * Function list:
 *   33 upper   34 lower    35 trim     36 split    37 join
 *   38 replace 39 find     40 rfind    41 starts_with 42 ends_with
 *   43 contains 44 substring 45 chars  46 lines    47 repeat
 *   48 pad_start 49 pad_end 50 parse_int
 *  145 ord(s, i?) -> int   146 chr(n) -> str
 * Conventions: lengths/indexes are Unicode code points; upper/lower use LCMapStringW on Windows
 * (UTF-8 -> UTF-16 -> map -> UTF-8), with an ASCII fallback off Windows.
 * Failure exits: invalid type/value -> E0515; parse_int overflow -> E0511.
 */
#include "stdlib.h"
#include "errors.h"
#include "utf8.h"
#include "strbuf.h"
#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* ------------------------------------------------------------------ */
/* General helpers                                                          */
/* ------------------------------------------------------------------ */

/* Wrap a byte range into a Str and return it; failure -> E9000 */
static Status return_bytes(NativeCall *c, const char *data, size_t n) {
    Str *s = str_new(data, n);
    if (!s) return nat_raise(c, SIU_E9000, "Failed to allocate string");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

/* Return the StrBuf content; oom -> E9000 */
static Status sb_return(NativeCall *c, StrBuf *sb) {
    if (sb->oom) {
        sb_free(sb);
        return nat_raise(c, SIU_E9000, "Out of memory");
    }
    Status st = return_bytes(c, sb->data, sb->len);
    sb_free(sb);
    return st;
}

/* Byte-level substring search; returns (size_t)-1 on no match */
static size_t find_bytes(const char *hay, size_t hlen, const char *needle, size_t nlen) {
    if (nlen == 0) return 0;
    if (nlen > hlen) return (size_t)-1;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (memcmp(hay + i, needle, nlen) == 0) return i;
    }
    return (size_t)-1;
}

/* Unicode White_Space (docs/04 §1.5 and trim requirements) */
static bool cp_is_ws(uint32_t cp) {
    if (cp >= 0x0009 && cp <= 0x000D) return true; /* \t..\r */
    if (cp == 0x0020 || cp == 0x0085 || cp == 0x00A0) return true;
    if (cp == 0x1680) return true;
    if (cp >= 0x2000 && cp <= 0x200A) return true;
    if (cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F) return true;
    if (cp == 0x3000) return true;
    return false;
}

/* Append a string built from a byte range to the list; failure -> E9000 and release out */
static Status push_bytes(NativeCall *c, List *out, const char *data, size_t n) {
    Str *s = str_new(data, n);
    if (!s) {
        list_release(out);
        return nat_raise(c, SIU_E9000, "Failed to allocate string");
    }
    Value v = v_str_owned(s);
    if (!list_push(out, v)) {
        value_release(v);
        list_release(out);
        return nat_raise(c, SIU_E9000, "Failed to grow the list");
    }
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 33 upper / 34 lower                                                 */
/* ------------------------------------------------------------------ */
#ifdef _WIN32
static Str *unicode_case_map(const Str *in, bool to_upper) {
    DWORD flags = to_upper ? LCMAP_UPPERCASE : LCMAP_LOWERCASE;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, in->data, (int)in->len_bytes,
                                   NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *src = (wchar_t *)siu_malloc((size_t)wlen * sizeof(wchar_t));
    if (!src) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, in->data, (int)in->len_bytes, src, wlen);

    int mlen = LCMapStringW(LOCALE_USER_DEFAULT, flags, src, wlen, NULL, 0);
    if (mlen <= 0) { siu_free(src); return NULL; }
    wchar_t *dst = (wchar_t *)siu_malloc((size_t)mlen * sizeof(wchar_t));
    if (!dst) { siu_free(src); return NULL; }
    int rout = LCMapStringW(LOCALE_USER_DEFAULT, flags, src, wlen, dst, mlen);
    siu_free(src);
    if (rout <= 0) { siu_free(dst); return NULL; }

    int blen = WideCharToMultiByte(CP_UTF8, 0, dst, rout, NULL, 0, NULL, NULL);
    if (blen <= 0) { siu_free(dst); return NULL; }
    char *buf = (char *)siu_malloc((size_t)blen);
    if (!buf) { siu_free(dst); return NULL; }
    WideCharToMultiByte(CP_UTF8, 0, dst, rout, buf, blen, NULL, NULL);
    siu_free(dst);
    Str *out = str_new(buf, (size_t)blen);
    siu_free(buf);
    return out;
}
#else
static Str *unicode_case_map(const Str *in, bool to_upper) {
    StrBuf sb;
    sb_init(&sb);
    for (size_t at = 0; at < in->len_bytes; ) {
        uint32_t cp;
        size_t next;
        if (!utf8_decode_at(in->data, in->len_bytes, at, &cp, &next)) {
            sb_appendc(&sb, in->data[at]); /* invalid bytes copied as-is (Siu strings are all valid) */
            at++;
            continue;
        }
        if (cp < 128) {
            char b = (char)(unsigned char)cp;
            if (to_upper && b >= 'a' && b <= 'z') b = (char)(b - 32);
            else if (!to_upper && b >= 'A' && b <= 'Z') b = (char)(b + 32);
            sb_appendc(&sb, b);
        } else {
            char enc[5];
            size_t w = utf8_write_cp(enc, cp);
            sb_append_len(&sb, enc, w);
        }
        at = next;
    }
    Str *out = sb.oom ? NULL : str_new(sb.data, sb.len);
    sb_free(&sb);
    return out;
}
#endif

static Status fn_upper(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    /* An empty string makes MultiByteToWideChar return 0, so handle it before the mapping. */
    Str *r = s->len_bytes == 0 ? str_new("", 0) : unicode_case_map(s, true);
    if (!r) return nat_raise(c, SIU_E9000, "Failed to allocate string");
    nat_return(c, v_str_owned(r));
    return SIU_OK;
}
static Status fn_lower(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    /* An empty string makes MultiByteToWideChar return 0, so handle it before the mapping. */
    Str *r = s->len_bytes == 0 ? str_new("", 0) : unicode_case_map(s, false);
    if (!r) return nat_raise(c, SIU_E9000, "Failed to allocate string");
    nat_return(c, v_str_owned(r));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 35 trim(s)                                                          */
/* ------------------------------------------------------------------ */
static Status fn_trim(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;

    size_t start = 0;
    size_t end = 0;
    bool seen = false;
    size_t at = 0;
    while (at < s->len_bytes) {
        uint32_t cp;
        size_t next;
        if (!utf8_decode_at(s->data, s->len_bytes, at, &cp, &next)) break;
        if (!cp_is_ws(cp)) {
            if (!seen) { start = at; seen = true; }
            end = next;
        }
        at = next;
    }
    return return_bytes(c, s->data + start, end - start);
}

/* ------------------------------------------------------------------ */
/* 36 split(s, sep) -> list<str>                                       */
/* ------------------------------------------------------------------ */
static Status fn_split(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *sep;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sep) != SIU_OK) return SIU_ERR;
    if (sep->len_bytes == 0) {
        return nat_raise(c, SIU_E0515,
                         "str.split separator must not be an empty string (use str.chars instead)");
    }
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate list");

    size_t start = 0;
    for (;;) {
        size_t i = find_bytes(s->data + start, s->len_bytes - start,
                              sep->data, sep->len_bytes);
        if (i == (size_t)-1) break;
        Status st = push_bytes(c, out, s->data + start, i);
        if (st != SIU_OK) return st;
        start += i + sep->len_bytes;
    }
    Status st = push_bytes(c, out, s->data + start, s->len_bytes - start);
    if (st != SIU_OK) return st;
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 37 join(parts, sep) -> str                                          */
/* ------------------------------------------------------------------ */
static Status fn_join(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *parts;
    Str *sep;
    if (nat_get_list(c, 0, &parts) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sep) != SIU_OK) return SIU_ERR;

    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < parts->len; i++) {
        const Value *e = &parts->items[i];
        if (e->type != V_STR) {
            sb_free(&sb);
            return nat_raise(c, SIU_E0515,
                             "str.join: element %d must be str; actual %s",
                             (int)i + 1, vtype_name(e->type));
        }
        if (i > 0) sb_append(&sb, sep->data);
        sb_append(&sb, e->as.s->data);
    }
    return sb_return(c, &sb);
}

/* ------------------------------------------------------------------ */
/* 38 replace(s, old, new) -> str (replace all)                          */
/* ------------------------------------------------------------------ */
static Status fn_replace(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    Str *s, *old, *nw;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &old) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 2, &nw) != SIU_OK) return SIU_ERR;
    if (old->len_bytes == 0) {
        return nat_raise(c, SIU_E0515, "str.replace old must not be an empty string");
    }
    StrBuf sb;
    sb_init(&sb);
    size_t start = 0;
    for (;;) {
        size_t i = find_bytes(s->data + start, s->len_bytes - start,
                              old->data, old->len_bytes);
        if (i == (size_t)-1) break;
        sb_append_len(&sb, s->data + start, i);
        sb_append(&sb, nw->data);
        start += i + old->len_bytes;
    }
    sb_append_len(&sb, s->data + start, s->len_bytes - start);
    return sb_return(c, &sb);
}

/* ------------------------------------------------------------------ */
/* 39 find / 40 rfind -> int (-1 on no match)                              */
/* ------------------------------------------------------------------ */
static int cp_find(Str *s, Str *sub, bool reverse) {
    if (sub->len_bytes == 0) return 0;
    if (sub->len_bytes > s->len_bytes) return -1;
    if (!reverse) {
        for (size_t i = 0; i <= s->len_cp; i++) {
            size_t b = utf8_byte_of_cp(s->data, s->len_bytes, i);
            if (b == (size_t)-1) break;
            if (b + sub->len_bytes <= s->len_bytes &&
                memcmp(s->data + b, sub->data, sub->len_bytes) == 0) {
                return (int)i;
            }
        }
        return -1;
    }
    for (size_t i = s->len_cp + 1; i-- > 0; ) {
        size_t b = utf8_byte_of_cp(s->data, s->len_bytes, i);
        if (b == (size_t)-1) continue;
        if (b + sub->len_bytes <= s->len_bytes &&
            memcmp(s->data + b, sub->data, sub->len_bytes) == 0) {
            return (int)i;
        }
    }
    return -1;
}
static Status fn_find(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *sub;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sub) != SIU_OK) return SIU_ERR;
    nat_return(c, v_int((int64_t)cp_find(s, sub, false)));
    return SIU_OK;
}
static Status fn_rfind(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *sub;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sub) != SIU_OK) return SIU_ERR;
    nat_return(c, v_int((int64_t)cp_find(s, sub, true)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 41 starts_with / 42 ends_with / 43 contains -> bool                 */
/* ------------------------------------------------------------------ */
static Status fn_starts_with(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *p;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &p) != SIU_OK) return SIU_ERR;
    bool ok = s->len_bytes >= p->len_bytes &&
              memcmp(s->data, p->data, p->len_bytes) == 0;
    nat_return(c, v_bool(ok));
    return SIU_OK;
}
static Status fn_ends_with(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *p;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &p) != SIU_OK) return SIU_ERR;
    bool ok = s->len_bytes >= p->len_bytes &&
              memcmp(s->data + (s->len_bytes - p->len_bytes), p->data,
                     p->len_bytes) == 0;
    nat_return(c, v_bool(ok));
    return SIU_OK;
}
static Status fn_contains(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s, *sub;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sub) != SIU_OK) return SIU_ERR;
    bool ok = find_bytes(s->data, s->len_bytes, sub->data, sub->len_bytes) !=
              (size_t)-1;
    nat_return(c, v_bool(ok));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 44 substring(s, start, end?) -> str                                 */
/* ------------------------------------------------------------------ */
static Status fn_substring(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    Str *s;
    int64_t start, end;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &start) != SIU_OK) return SIU_ERR;
    end = (int64_t)s->len_cp;
    if (c->argc >= 3 && nat_get_int(c, 2, &end) != SIU_OK) return SIU_ERR;

    size_t len = s->len_cp;
    if (start < 0) start = 0;
    if ((size_t)start > len) start = (int64_t)len;
    if (end < 0) end = 0;
    if ((size_t)end > len) end = (int64_t)len;
    if (start > end) return return_bytes(c, "", 0);

    size_t b1 = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)start);
    size_t b2 = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)end);
    if (b1 == (size_t)-1 || b2 == (size_t)-1) return return_bytes(c, "", 0);
    return return_bytes(c, s->data + b1, b2 - b1);
}

/* ------------------------------------------------------------------ */
/* 45 chars(s) -> list<str>                                            */
/* ------------------------------------------------------------------ */
static Status fn_chars(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate list");
    size_t at = 0;
    while (at < s->len_bytes) {
        uint32_t cp;
        size_t next;
        if (!utf8_decode_at(s->data, s->len_bytes, at, &cp, &next)) break;
        char enc[5];
        size_t w = utf8_write_cp(enc, cp);
        Status st = push_bytes(c, out, enc, w);
        if (st != SIU_OK) return st;
        at = next;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 46 lines(s) -> list<str>                                            */
/* ------------------------------------------------------------------ */
static Status fn_lines(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate list");

    size_t start = 0;
    size_t len = s->len_bytes;
    for (size_t i = 0; i <= len; i++) {
        if (i != len && s->data[i] != '\n') continue;
        size_t seg_end = i;
        if (seg_end > start && s->data[seg_end - 1] == '\r') seg_end--;
        if (i == len && seg_end == start && start > 0 && s->data[i - 1] == '\n') {
            break; /* a trailing newline does not produce an empty line */
        }
        Status st = push_bytes(c, out, s->data + start, seg_end - start);
        if (st != SIU_OK) return st;
        start = i + 1;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 47 repeat(s, n) -> str                                              */
/* ------------------------------------------------------------------ */
static Status fn_repeat(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *s;
    int64_t n;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &n) != SIU_OK) return SIU_ERR;
    if (n < 0) {
        return nat_raise(c, SIU_E0515, "str.repeat count must not be negative; actual %lld",
                         (long long)n);
    }
    StrBuf sb;
    sb_init(&sb);
    for (int64_t i = 0; i < n; i++) sb_append(&sb, s->data);
    return sb_return(c, &sb);
}

/* ------------------------------------------------------------------ */
/* 48 pad_start / 49 pad_end -> str                                    */
/* ------------------------------------------------------------------ */
static Status do_pad(NativeCall *c, bool at_start) {
    Str *s;
    int64_t width;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &width) != SIU_OK) return SIU_ERR;
    Str *pad = NULL;
    if (c->argc >= 3) {
        if (nat_get_str(c, 2, &pad) != SIU_OK) return SIU_ERR;
    }
    const char *pad_bytes = pad ? pad->data : " ";
    size_t pad_cp = pad ? pad->len_cp : 1;
    if (pad_cp != 1) {
        return nat_raise(c, SIU_E0515,
                         "str.%s pad must be a single code point; actual %d",
                         at_start ? "pad_start" : "pad_end", (int)pad_cp);
    }
    size_t pad_len = pad ? pad->len_bytes : 1;

    if (width <= (int64_t)s->len_cp) {
        nat_return(c, *nat_arg(c, 0)); /* return as-is, transferring the argv reference */
        return SIU_OK;
    }
    int64_t extra = width - (int64_t)s->len_cp;
    StrBuf sb;
    sb_init(&sb);
    if (at_start) {
        for (int64_t i = 0; i < extra; i++) sb_append_len(&sb, pad_bytes, pad_len);
        sb_append(&sb, s->data);
    } else {
        sb_append(&sb, s->data);
        for (int64_t i = 0; i < extra; i++) sb_append_len(&sb, pad_bytes, pad_len);
    }
    return sb_return(c, &sb);
}
static Status fn_pad_start(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    return do_pad(c, true);
}
static Status fn_pad_end(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    return do_pad(c, false);
}

/* ------------------------------------------------------------------ */
/* 50 parse_int(s) -> int                                              */
/* ------------------------------------------------------------------ */
static Status fn_parse_int(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;

    const char *p = s->data;
    while (isspace((unsigned char)*p)) p++;
    const char *num = p;            /* let strtoll handle the sign as well; do not skip it */
    if (*p == '+' || *p == '-') p++;
    if (!isdigit((unsigned char)*p)) {
        return nat_raise(c, SIU_E0515, "str.parse_int cannot parse \"%s\"", s->data);
    }
    errno = 0;
    char *end = NULL;
    long long r = strtoll(num, &end, 10);
    if (errno == ERANGE) {
        return nat_raise(c, SIU_E0511, "str.parse_int overflow: \"%s\" is out of int64 range",
                         s->data);
    }
    if (end == p) {
        return nat_raise(c, SIU_E0515, "str.parse_int cannot parse \"%s\"", s->data);
    }
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') {
        return nat_raise(c, SIU_E0515, "str.parse_int cannot parse \"%s\"", s->data);
    }
    nat_return(c, v_int((int64_t)r));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 145 ord(s, i?) -> int (by Unicode code point, 0-based; i defaults to 0)            */
/* ------------------------------------------------------------------ */
static Status fn_ord(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    int64_t i = 0;
    if (c->argc >= 2 && nat_get_int(c, 1, &i) != SIU_OK) return SIU_ERR;

    size_t len = s->len_cp;
    if (i < 0 || (size_t)i >= len) {
        return nat_raise(c, SIU_E0503,
                         "str.ord: index %lld is out of range (length %d, valid 0..%d)",
                         (long long)i, (int)len, (int)(len == 0 ? 0 : len - 1));
    }
    size_t byte_off = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)i);
    if (byte_off == (size_t)-1) {
        return nat_raise(c, SIU_E0503,
                         "str.ord: index %lld is out of range (length %d, valid 0..%d)",
                         (long long)i, (int)len, (int)(len == 0 ? 0 : len - 1));
    }
    uint32_t cp = 0;
    size_t next = 0;
    if (!utf8_decode_at(s->data, s->len_bytes, byte_off, &cp, &next)) {
        return nat_raise(c, SIU_E0503,
                         "str.ord: index %lld is out of range (length %d, valid 0..%d)",
                         (long long)i, (int)len, (int)(len == 0 ? 0 : len - 1));
    }
    nat_return(c, v_int((int64_t)cp));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 146 chr(n) -> str (valid Unicode code point -> single-code-point UTF-8 string)             */
/* ------------------------------------------------------------------ */
static Status fn_chr(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[0];
    if (v->type != V_INT) {
        /* Per docs/04 row 146: non-int also maps to E0314 (kept separate from E0515) */
        return nat_raise(c, SIU_E0314,
                         "Code point must be an int in 0..0x10FFFF; actual %s",
                         vtype_name(v->type));
    }
    int64_t n = v->as.i;
    if (n < 0 || n > 0x10FFFF) {
        return nat_raise(c, SIU_E0314,
                         "Code point must be in 0..0x10FFFF; actual = %lld", (long long)n);
    }
    uint32_t cp = (uint32_t)n;
    if (cp >= 0xD800 && cp <= 0xDFFF) {
        return nat_raise(c, SIU_E0314,
                         "Code point %lld falls in the Unicode surrogate range (0xD800..0xDFFF), not a valid character",
                         (long long)n);
    }
    /* Build the single-code-point string with the existing UTF-8 encoding helper */
    char enc[5];
    size_t w = utf8_write_cp(enc, cp);
    if (w == 0) {
        return nat_raise(c, SIU_E0314,
                         "Code point must be in 0..0x10FFFF; actual = %lld", (long long)n);
    }
    return return_bytes(c, enc, w);
}

/* ------------------------------------------------------------------ */
/* Registry                                                               */
/* ------------------------------------------------------------------ */
static const NativeEntry entries[] = {
    {"str", "upper",       fn_upper,       1, 1, false, "upper(s) -> str",                 "str",        "raise:SIU-E0515", false, 33},
    {"str", "lower",       fn_lower,       1, 1, false, "lower(s) -> str",                 "str",        "raise:SIU-E0515", false, 34},
    {"str", "trim",        fn_trim,        1, 1, false, "trim(s) -> str",                  "str",        "raise:SIU-E0515", false, 35},
    {"str", "split",       fn_split,       2, 2, false, "split(s, sep) -> list<str>",      "list<str>",  "raise:SIU-E0515", false, 36},
    {"str", "join",        fn_join,        2, 2, false, "join(parts, sep) -> str",         "str",        "raise:SIU-E0515", false, 37},
    {"str", "replace",     fn_replace,     3, 3, false, "replace(s, old, new) -> str",     "str",        "raise:SIU-E0515", false, 38},
    {"str", "find",        fn_find,        2, 2, false, "find(s, sub) -> int",             "int",        "raise:SIU-E0515", false, 39},
    {"str", "rfind",       fn_rfind,       2, 2, false, "rfind(s, sub) -> int",            "int",        "raise:SIU-E0515", false, 40},
    {"str", "starts_with", fn_starts_with, 2, 2, false, "starts_with(s, prefix) -> bool",  "bool",       "raise:SIU-E0515", false, 41},
    {"str", "ends_with",   fn_ends_with,   2, 2, false, "ends_with(s, suffix) -> bool",    "bool",       "raise:SIU-E0515", false, 42},
    {"str", "contains",    fn_contains,    2, 2, false, "contains(s, sub) -> bool",        "bool",       "raise:SIU-E0515", false, 43},
    {"str", "substring",   fn_substring,   2, 3, false, "substring(s, start, end?) -> str","str",        "raise:SIU-E0515", false, 44},
    {"str", "chars",       fn_chars,       1, 1, false, "chars(s) -> list<str>",           "list<str>",  "raise:SIU-E0515", false, 45},
    {"str", "lines",       fn_lines,       1, 1, false, "lines(s) -> list<str>",           "list<str>",  "raise:SIU-E0515", false, 46},
    {"str", "repeat",      fn_repeat,      2, 2, false, "repeat(s, n) -> str",             "str",        "raise:SIU-E0515", false, 47},
    {"str", "pad_start",   fn_pad_start,   2, 3, false, "pad_start(s, width, pad?) -> str","str",        "raise:SIU-E0515", false, 48},
    {"str", "pad_end",     fn_pad_end,     2, 3, false, "pad_end(s, width, pad?) -> str",  "str",        "raise:SIU-E0515", false, 49},
    {"str", "parse_int",   fn_parse_int,   1, 1, false, "parse_int(s) -> int",             "int",        "raise:SIU-E0515", false, 50},
    {"str", "ord",         fn_ord,         1, 2, false, "ord(s, i?) -> int",               "int",        "raise:SIU-E0503/E0515", false, 145},
    {"str", "chr",         fn_chr,         1, 1, false, "chr(n) -> str",                   "str",        "raise:SIU-E0314", false, 146},
};

size_t mod_str_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof(entries) / sizeof(entries[0]);
}
