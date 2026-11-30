/* Siu path 模块（docs/04 §9，doc_row 95..101）
 *   95 path.join(...parts) -> str      至少 1 个 str；遇绝对路径段从该段重新开始
 *   96 path.basename(p) -> str         末尾分隔符不算文件名
 *   97 path.dirname(p) -> str          无目录部分返回 ""
 *   98 path.ext(p) -> str              含点（".txt"）；无扩展名 ""；".bashrc" 视为无扩展名
 *   99 path.stem(p) -> str             去目录与最后一段扩展名
 *  100 path.absolute(p) -> str         基于当前工作目录，不检查存在
 *  101 path.normalize(p) -> str        折叠 . / .. 与重复分隔符；保留盘符
 *
 * 内部约定：Windows 下 '/' 与 '\' 都视为分隔符；输出统一用 '/'。
 * 失败码：E0515（参数类型/个数）；E0604（absolute 取工作目录失败）。
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>   /* getcwd */
#endif

/* ---------- 基础判断 ---------- */

static bool is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/* Windows 绝对：盘符 C:、UNC \\server、或根目录 / ; Posix：开头 / */
static bool path_is_absolute(const char *p) {
    if (!p || !*p) return false;
    if (p[0] == '/') return true;
#ifdef _WIN32
    if (p[0] == '\\') return true;
    if (((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':') {
        return true;
    }
#endif
    return false;
}

/* ---------- 裸字符串助手（返回 siu_malloc 内存，调用方 siu_free） ---------- */

static char *str_dup_empty_ok(const char *s) {
    return siu_strdup(s ? s : "");
}

/* basename：末尾分隔符不算文件名 */
static char *raw_basename(const char *p) {
    size_t len = strlen(p);
    while (len > 0 && is_sep(p[len - 1])) len--;
    if (len == 0) return str_dup_empty_ok("");
    size_t i = len;
    while (i > 0 && !is_sep(p[i - 1])) i--;
    return siu_strndup(p + i, len - i);
}

/* dirname：无目录部分返回 ""；根路径返回 "/" */
static char *raw_dirname(const char *p) {
    size_t len = strlen(p);
    while (len > 0 && is_sep(p[len - 1])) len--;
    if (len == 0) return str_dup_empty_ok("");
    size_t i = len;
    while (i > 0 && !is_sep(p[i - 1])) i--;
    if (i == 0) return str_dup_empty_ok("");          /* 没有目录部分 */
    size_t dlen = i;
    while (dlen > 0 && is_sep(p[dlen - 1])) dlen--;
    if (dlen == 0) return str_dup_empty_ok("/");      /* 绝对路径："/foo" 的 dirname 是 "/" */
    return siu_strndup(p, dlen);
}

/* ext：含点；".bashrc"/"." /".." 视为无扩展名 */
static char *raw_ext(const char *p) {
    char *base = raw_basename(p);
    size_t n = strlen(base);
    size_t dot = (size_t)-1;
    for (size_t k = n; k-- > 0;) {
        if (base[k] == '.') { dot = k; break; }
    }
    if (dot == (size_t)-1 || dot == 0) {
        siu_free(base);
        return str_dup_empty_ok("");
    }
    char *r = str_dup_empty_ok(base + dot);
    siu_free(base);
    return r;
}

/* stem：去目录与最后一段扩展名 */
static char *raw_stem(const char *p) {
    char *base = raw_basename(p);
    size_t n = strlen(base);
    size_t dot = (size_t)-1;
    for (size_t k = n; k-- > 0;) {
        if (base[k] == '.') { dot = k; break; }
    }
    if (dot == (size_t)-1 || dot == 0) {
        return base;   /* 无扩展名或隐藏文件：整体就是 stem */
    }
    base[dot] = '\0';
    return base;
}

/* normalize：折叠 . / .. 与重复分隔符；保留盘符、UNC 与长路径前缀（//?/ 与 //./） */
static char *raw_normalize(const char *p) {
    char *w = str_dup_empty_ok(p);
    if (!w) return NULL;
    size_t wl = strlen(w);
    for (size_t k = 0; k < wl; k++) {
        if (w[k] == '\\') w[k] = '/';
    }

    /* 长路径/设备前缀：//?/ 与 //./ 原样保留，不当作 UNC（不要把 ? 当主机名） */
    bool longprefix = false;
    const char *longprefix_text = NULL;
    size_t prefix_len = 0;
    if (wl >= 4 && w[0] == '/' && w[1] == '/' && w[2] == '?' && w[3] == '/') {
        longprefix = true; longprefix_text = "//?/"; prefix_len = 4;
    } else if (wl >= 4 && w[0] == '/' && w[1] == '/' && w[2] == '.' && w[3] == '/') {
        longprefix = true; longprefix_text = "//./"; prefix_len = 4;
    }

    bool unc     = (!longprefix && wl >= 2 && w[0] == '/' && w[1] == '/');
    bool drive   = (!longprefix && !unc && wl >= 2 && w[1] == ':' &&
                    ((w[0] >= 'a' && w[0] <= 'z') || (w[0] >= 'A' && w[0] <= 'Z')));
    bool rooted  = (!longprefix && !unc && !drive && wl >= 1 && w[0] == '/');

    StrBuf out;
    sb_init(&out);
    size_t pos = 0;

    if (longprefix) {
        sb_append(&out, longprefix_text);
        pos = prefix_len;
        /* 前缀后若紧跟盘符 D:，把它当普通组件处理（不额外加斜杠） */
    } else if (unc) {
        sb_append(&out, "//");
        pos = 2;
        for (int part = 0; part < 2; part++) {
            size_t j = pos;
            while (j < wl && w[j] != '/') j++;
            sb_append_len(&out, w + pos, j - pos);
            pos = j;
            if (part == 0 && pos < wl) { sb_appendc(&out, '/'); pos++; }
        }
    } else if (drive) {
        sb_append_len(&out, w, 2);
        pos = 2;
        if (pos < wl && w[pos] == '/') { sb_appendc(&out, '/'); pos++; }
    } else if (rooted) {
        sb_appendc(&out, '/');
        pos = 1;
    }

    /* 组件栈（每个组件是 w 里的一段） */
    typedef struct { size_t off; size_t len; } Comp;
    Comp *st = (Comp *)siu_malloc(sizeof(Comp) * (wl + 1));
    if (!st) {
        sb_free(&out);
        siu_free(w);
        return NULL;
    }
    size_t nst = 0;

    size_t i = pos;
    while (i < wl) {
        size_t j = i;
        while (j < wl && w[j] != '/') j++;
        size_t clen = j - i;
        if (clen > 0) {
            if (clen == 1 && w[i] == '.') {
                /* 跳过当前目录 */
            } else if (clen == 2 && w[i] == '.' && w[i + 1] == '.') {
                /* 仅当栈顶是"普通组件"时才向上抵消；前导 .. 互相累加，不吞掉。
                 * 根/盘符/UNC 之上的 .. 直接丢弃。 */
                if (nst > 0) {
                    Comp top = st[nst - 1];
                    bool top_is_dotdot =
                        (top.len == 2 && w[top.off] == '.' && w[top.off + 1] == '.');
                    if (!top_is_dotdot) {
                        nst--;
                    } else {
                        st[nst].off = i; st[nst].len = 2; nst++;
                    }
                } else if (!unc && !drive && !rooted) {
                    st[nst].off = i; st[nst].len = 2; nst++;  /* 相对路径开头的 .. 保留 */
                }
                /* 根之上的 .. 直接丢弃 */
            } else {
                st[nst].off = i; st[nst].len = clen; nst++;
            }
        }
        i = j + 1;
    }

    for (size_t k = 0; k < nst; k++) {
        if (out.len > 0 && out.data[out.len - 1] != '/') sb_appendc(&out, '/');
        sb_append_len(&out, w + st[k].off, st[k].len);
    }

    siu_free(st);
    siu_free(w);

    if (out.oom) {
        sb_free(&out);
        return NULL;
    }
    if (out.len == 0) {
        sb_free(&out);
        return str_dup_empty_ok(".");
    }
    return sb_take(&out);
}

/* ---------- 统一把 C 字符串包成 Siu str 返回 ---------- */

static Status return_raw(NativeCall *c, char *raw) {
    if (!raw) return nat_raise(c, SIU_E9000, "内存不足");
    Value r = v_str(raw);
    siu_free(raw);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "内存不足");
    nat_return(c, r);
    return SIU_OK;
}

/* ---------- 各函数 ---------- */

static Status fn_path_join(NativeCall *c) {
    if (nat_check_arity(c, 1, -1) != SIU_OK) return SIU_ERR;

    StrBuf sb;
    sb_init(&sb);
    for (int i = 0; i < c->argc; i++) {
        Str *s;
        if (nat_get_str(c, i, &s) != SIU_OK) { sb_free(&sb); return SIU_ERR; }
        const char *part = s->data;
        if (path_is_absolute(part)) {
            sb_reset(&sb);
        } else if (sb.len > 0) {
            sb_appendc(&sb, '/');
        }
        /* 每段内部统一把 '\' 转成 '/'，避免盘符段保留 '\' 而其余段用 '/' 的混用 */
        for (const char *q = part; *q; q++) {
            char ch = (*q == '\\') ? '/' : *q;
            sb_appendc(&sb, ch);
        }
        if (sb.oom) { sb_free(&sb); return nat_raise(c, SIU_E9000, "内存不足"); }
    }
    Value r = v_str(sb_cstr(&sb));
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "内存不足");
    nat_return(c, r);
    return SIU_OK;
}

static Status fn_path_basename(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    return return_raw(c, raw_basename(s->data));
}

static Status fn_path_dirname(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    return return_raw(c, raw_dirname(s->data));
}

static Status fn_path_ext(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    return return_raw(c, raw_ext(s->data));
}

static Status fn_path_stem(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    return return_raw(c, raw_stem(s->data));
}

static Status fn_path_normalize(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    return return_raw(c, raw_normalize(s->data));
}

static Status fn_path_absolute(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    const char *p = s->data;

#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_UTF8, 0, p, -1, NULL, 0);
    if (wn <= 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：不是合法 UTF-8", p);
    wchar_t *wp = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)wn);
    if (!wp) return nat_raise(c, SIU_E9000, "内存不足");
    MultiByteToWideChar(CP_UTF8, 0, p, -1, wp, wn);

    DWORD cap = 4096;
    wchar_t *wout = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)cap);
    if (!wout) { siu_free(wp); return nat_raise(c, SIU_E9000, "内存不足"); }
    DWORD r = GetFullPathNameW(wp, cap, wout, NULL);
    if (r == 0) {
        DWORD e = GetLastError();
        siu_free(wout);
        siu_free(wp);
        char tmp[128];
        snprintf(tmp, sizeof tmp, "错误码 %lu", (unsigned long)e);
        return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", p, tmp);
    }
    if (r >= cap) {
        /* 极长路径：按需要长度重试一次 */
        siu_free(wout);
        cap = r + 1;
        wout = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)cap);
        if (!wout) { siu_free(wp); return nat_raise(c, SIU_E9000, "内存不足"); }
        r = GetFullPathNameW(wp, cap, wout, NULL);
        if (r == 0) { siu_free(wout); siu_free(wp); return nat_raise(c, SIU_E0604, "路径 “%s” 不可用", p); }
    }
    siu_free(wp);

    int un = WideCharToMultiByte(CP_UTF8, 0, wout, -1, NULL, 0, NULL, NULL);
    if (un <= 0) { siu_free(wout); return nat_raise(c, SIU_E0604, "路径 “%s” 不可用", p); }
    char *u8 = (char *)siu_malloc((size_t)un);
    if (!u8) { siu_free(wout); return nat_raise(c, SIU_E9000, "内存不足"); }
    WideCharToMultiByte(CP_UTF8, 0, wout, -1, u8, un, NULL, NULL);
    siu_free(wout);

    char *norm = raw_normalize(u8);   /* 统一分隔符为 '/' */
    siu_free(u8);
    return return_raw(c, norm);
#else
    char *abs;
    if (path_is_absolute(p)) {
        abs = raw_normalize(p);
    } else {
        StrBuf sb; sb_init(&sb);
        char cwd[4096];
        if (!getcwd(cwd, sizeof cwd)) {
            return nat_raise(c, SIU_E0604, "无法获取当前工作目录");
        }
        sb_append(&sb, cwd);
        sb_appendc(&sb, '/');
        sb_append(&sb, p);
        char *joined = sb_take(&sb);
        if (!joined) return nat_raise(c, SIU_E9000, "内存不足");
        abs = raw_normalize(joined);
        siu_free(joined);
    }
    return return_raw(c, abs);
#endif
}

static const NativeEntry entries[] = {
    { "path", "join",      fn_path_join,      1, -1, true,  "join(...parts) -> str",   "str", "raise:SIU-E0515", false,  95 },
    { "path", "basename",  fn_path_basename,  1,  1, false, "basename(p) -> str",      "str", "raise:SIU-E0515", false,  96 },
    { "path", "dirname",   fn_path_dirname,   1,  1, false, "dirname(p) -> str",       "str", "raise:SIU-E0515", false,  97 },
    { "path", "ext",       fn_path_ext,       1,  1, false, "ext(p) -> str",           "str", "raise:SIU-E0515", false,  98 },
    { "path", "stem",      fn_path_stem,      1,  1, false, "stem(p) -> str",          "str", "raise:SIU-E0515", false,  99 },
    { "path", "absolute",  fn_path_absolute,  1,  1, false, "absolute(p) -> str",      "str", "raise:SIU-E0604", false, 100 },
    { "path", "normalize", fn_path_normalize, 1,  1, false, "normalize(p) -> str",     "str", "raise:SIU-E0515", false, 101 },
};

size_t mod_path_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
