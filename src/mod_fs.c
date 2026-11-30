/* Siu fs 模块（docs/04 §8，doc_row 85..94；另 doc_row 144 = write_bytes）
 *  85 fs.read_text(path) -> str        UTF-8 读取；不存在/不可读 → E0601（note 带系统错误原文）
 *  86 fs.write_text(path, s) -> nil    覆盖写 UTF-8；失败 E0603
 *  87 fs.append_text(path, s) -> nil   追加；不存在则创建；失败 E0603
 *  88 fs.exists(path) -> bool          不存在返回 false；路径非法/权限异常 → E0604
 *  89 fs.is_file(path) -> bool         不存在返回 false
 *  90 fs.is_dir(path) -> bool          不存在返回 false
 *  91 fs.list_dir(path) -> list<str>   只返回名称、按字典序；不是目录 → E0604
 *  92 fs.mkdir(path) -> nil            递归创建；已存在目录不报错；同名文件 → E0604
 *  93 fs.remove(path) -> nil           删文件或空目录；非空目录 → E0604（不递归）
 *  94 fs.rename(old, new) -> nil       同盘改名/移动；跨盘失败 → E0604（给系统原因）
 * 144 fs.write_bytes(path, bytes) -> nil 二进制精确写；先全量校验再原子写；越界 E0313，失败 E0604
 *
 * 内部统一 UTF-8 路径；Windows 下 MultiByteToWideChar(CP_UTF8) + Win32 API。
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#endif

/* ---------- Windows: UTF-8 <-> wide ---------- */

#ifdef _WIN32

static wchar_t *utf8_to_w(const char *u8) {
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)n);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    /* Win32 文件 API 一律用反斜杠 */
    for (wchar_t *q = w; *q; q++) if (*q == L'/') *q = L'\\';

    /* 超长路径自动加 \\?\ 前缀（Win32 默认 MAX_PATH=260 限制）。
     * 仅对带盘符的绝对路径加；UNC \\server 与已带 \\?\ / \\.\ 的不动。 */
    size_t L = wcslen(w);
    bool already_prefixed =
        (L >= 4 && w[0] == L'\\' && w[1] == L'\\' &&
         (w[2] == L'?' || w[2] == L'.') && w[3] == L'\\');
    bool has_drive =
        (L >= 3 && ((w[0] >= L'a' && w[0] <= L'z') || (w[0] >= L'A' && w[0] <= L'Z'))
         && w[1] == L':' && w[2] == L'\\');
    if (!already_prefixed && has_drive && L >= MAX_PATH) {
        size_t need = L + 4 + 1;
        wchar_t *w2 = (wchar_t *)siu_malloc(sizeof(wchar_t) * need);
        if (w2) {
            wcscpy(w2, L"\\\\?\\");
            wcscat(w2, w);
        }
        siu_free(w);
        return w2 ? w2 : NULL;
    }
    return w;
}

static char *w_to_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *u = (char *)siu_malloc((size_t)n);
    if (!u) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL);
    return u;
}

/* 系统错误原文（UTF-8，siu_free） */
static char *win_err_text(DWORD e) {
    wchar_t *msg = NULL;
    DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&msg, 0, NULL);
    if (n == 0 || !msg) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "错误码 %lu", (unsigned long)e);
        return siu_strdup(tmp);
    }
    size_t L = wcslen(msg);
    while (L > 0 && (msg[L - 1] == L'\r' || msg[L - 1] == L'\n' || msg[L - 1] == L'.')) {
        msg[--L] = L'\0';
    }
    char *u = w_to_utf8(msg);
    LocalFree(msg);
    return u ? u : siu_strdup("未知系统错误");
}

/* 返回：1=存在；0=不存在；-1=异常（*err_out 带 GetLastError） */
static int fs_stat(const char *path, bool *is_dir, DWORD *err_out) {
    wchar_t *w = utf8_to_w(path);
    if (!w) { *err_out = ERROR_INVALID_NAME; return -1; }
    DWORD attr = GetFileAttributesW(w);
    siu_free(w);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        *err_out = e;
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return 0;
        return -1;
    }
    *is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return 1;
}

/* 抛 E0604，消息带系统原文 */
static Status raise_path_err(NativeCall *c, const char *path, DWORD e) {
    char *et = win_err_text(e);
    Status r = nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s",
                         path, et ? et : "未知错误");
    siu_free(et);
    return r;
}

#else  /* ---- POSIX 最小回退（本机构建不编译，仅为跨平台留形） ---- */

static int fs_stat(const char *path, bool *is_dir, int *err_out) {
    struct stat st;
    if (stat(path, &st) != 0) {
        *err_out = errno;
        if (errno == ENOENT) return 0;
        return -1;
    }
    *is_dir = S_ISDIR(st.st_mode);
    return 1;
}
#endif

/* ---------- 85 read_text ---------- */

static Status fn_fs_read_text(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：路径不是合法 UTF-8", path);
    FILE *f = _wfopen(w, L"rb");
    siu_free(w);
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) {
#ifdef _WIN32
        /* docs/04 row 85：不存在/不可读统一 E0601（note 带系统错误原文） */
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0601, "无法读取文件 “%s”：%s",
                             path, et ? et : "未知错误");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：%s", path, strerror(errno));
#endif
    }

    StrBuf sb;
    sb_init(&sb);
    char buf[8192];
    size_t n;
    bool oom = false;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (!sb_append_len(&sb, buf, n)) { oom = true; break; }
    }
    bool readerr = ferror(f);
    fclose(f);
    if (oom || readerr) {
        sb_free(&sb);
        return nat_raise(c, SIU_E0602, "读取 “%s” 失败：%s",
                         path, oom ? "内存不足" : strerror(errno));
    }

    /* 跳过 UTF-8 BOM */
    const char *d = sb_cstr(&sb);
    size_t len = sb.len;
    size_t off = 0;
    if (len >= 3 && (unsigned char)d[0] == 0xEF &&
        (unsigned char)d[1] == 0xBB && (unsigned char)d[2] == 0xBF) {
        off = 3;
    }
    Value r = v_str(d + off);
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "内存不足");
    nat_return(c, r);
    return SIU_OK;
}

/* ---------- 86 write_text / 87 append_text ---------- */

static Status fs_write_bytes(NativeCall *c, const char *path,
                             const char *data, size_t dlen, bool append) {
#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0603, "写入 “%s” 失败：路径不是合法 UTF-8", path);
    FILE *f = _wfopen(w, append ? L"ab" : L"wb");
    siu_free(w);
#else
    FILE *f = fopen(path, append ? "ab" : "wb");
#endif
    if (!f) {
#ifdef _WIN32
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0603, "写入 “%s” 失败：%s", path, et ? et : "未知错误");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0603, "写入 “%s” 失败：%s", path, strerror(errno));
#endif
    }
    bool ok = true;
    if (dlen > 0 && fwrite(data, 1, dlen, f) != dlen) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
#ifdef _WIN32
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0603, "写入 “%s” 失败：%s", path, et ? et : "未知错误");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0603, "写入 “%s” 失败：%s", path, strerror(errno));
#endif
    }
    return SIU_OK;
}

static Status fn_fs_write_text(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *sp, *data;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &data) != SIU_OK) return SIU_ERR;
    Status st = fs_write_bytes(c, sp->data, data->data, data->len_bytes, false);
    if (st != SIU_OK) return st;
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_fs_append_text(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *sp, *data;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &data) != SIU_OK) return SIU_ERR;
    Status st = fs_write_bytes(c, sp->data, data->data, data->len_bytes, true);
    if (st != SIU_OK) return st;
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- 88 exists / 89 is_file / 90 is_dir ---------- */

static Status fn_fs_exists(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    bool is_dir = false;
#ifdef _WIN32
    DWORD e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return raise_path_err(c, sp->data, e);
#else
    int e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", sp->data, strerror(e));
#endif
    nat_return(c, v_bool(r == 1));
    return SIU_OK;
}

static Status fn_fs_is_file(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    bool is_dir = false;
#ifdef _WIN32
    DWORD e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return raise_path_err(c, sp->data, e);
#else
    int e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", sp->data, strerror(e));
#endif
    nat_return(c, v_bool(r == 1 && !is_dir));
    return SIU_OK;
}

static Status fn_fs_is_dir(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    bool is_dir = false;
#ifdef _WIN32
    DWORD e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return raise_path_err(c, sp->data, e);
#else
    int e = 0;
    int r = fs_stat(sp->data, &is_dir, &e);
    if (r < 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", sp->data, strerror(e));
#endif
    nat_return(c, v_bool(r == 1 && is_dir));
    return SIU_OK;
}

/* ---------- 91 list_dir ---------- */

#ifdef _WIN32
static int cmp_strp(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}
#endif

static Status fn_fs_list_dir(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：不是合法 UTF-8", path);
    size_t wlen = wcslen(w);
    while (wlen > 0 && (w[wlen - 1] == L'\\' || w[wlen - 1] == L'/')) w[--wlen] = L'\0';
    wchar_t *pat = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wlen + 3));
    if (!pat) { siu_free(w); return nat_raise(c, SIU_E9000, "内存不足"); }
    wcscpy(pat, w);
    wcscpy(pat + wlen, L"\\*");
    siu_free(w);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        siu_free(pat);
        bool is_dir = false;
        DWORD e2 = 0;
        int st = fs_stat(path, &is_dir, &e2);
        if (st == 1 && !is_dir) {
            return nat_raise(c, SIU_E0604, "路径 “%s” 不是目录", path);
        }
        return raise_path_err(c, path, e);
    }

    char **names = NULL;
    size_t nnames = 0, cap = 0;
    for (;;) {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            char *u = w_to_utf8(fd.cFileName);
            if (!u) {
                FindClose(h);
                for (size_t k = 0; k < nnames; k++) siu_free(names[k]);
                siu_free(names);
                siu_free(pat);
                return nat_raise(c, SIU_E9000, "内存不足");
            }
            if (nnames == cap) {
                size_t ncap = cap ? cap * 2 : 8;
                char **nn = (char **)siu_realloc(names, sizeof(char *) * ncap);
                if (!nn) {
                    FindClose(h);
                    siu_free(u);
                    for (size_t k = 0; k < nnames; k++) siu_free(names[k]);
                    siu_free(names);
                    siu_free(pat);
                    return nat_raise(c, SIU_E9000, "内存不足");
                }
                names = nn;
                cap = ncap;
            }
            names[nnames++] = u;
        }
        if (!FindNextFileW(h, &fd)) break;
    }
    FindClose(h);
    siu_free(pat);

    qsort(names, nnames, sizeof(char *), cmp_strp);

    List *l = list_new();
    if (!l) {
        for (size_t k = 0; k < nnames; k++) siu_free(names[k]);
        siu_free(names);
        return nat_raise(c, SIU_E9000, "内存不足");
    }
    for (size_t k = 0; k < nnames; k++) {
        Value item = v_str(names[k]);
        siu_free(names[k]);
        if (item.type == V_NIL || !list_push(l, item)) {
            if (item.type != V_NIL) value_release(item);
            list_release(l);
            for (size_t k2 = k + 1; k2 < nnames; k2++) siu_free(names[k2]);
            siu_free(names);
            return nat_raise(c, SIU_E9000, "内存不足");
        }
    }
    siu_free(names);
    nat_return(c, v_list(l));
    return SIU_OK;
#else
    DIR *d = opendir(path);
    if (!d) {
        if (errno == ENOTDIR) return nat_raise(c, SIU_E0604, "路径 “%s” 不是目录", path);
        return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", path, strerror(errno));
    }
    List *l = list_new();
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (!list_push(l, v_str(ent->d_name))) { closedir(d); list_release(l); return nat_raise(c, SIU_E9000, "内存不足"); }
    }
    closedir(d);
    /* POSIX 下再排序 */
    /* 简单冒泡（目录项数量小） */
    size_t n = l->len;
    for (size_t a = 0; a + 1 < n; a++) {
        for (size_t b = a + 1; b < n; b++) {
            if (strcmp(l->items[a].as.s->data, l->items[b].as.s->data) > 0) {
                Value t = l->items[a]; l->items[a] = l->items[b]; l->items[b] = t;
            }
        }
    }
    nat_return(c, v_list(l));
    return SIU_OK;
#endif
}

/* ---------- 92 mkdir（递归） ---------- */

static Status fn_fs_mkdir(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

#ifdef _WIN32
    bool is_dir = false;
    DWORD e = 0;
    int st = fs_stat(path, &is_dir, &e);
    if (st == 1) {
        if (is_dir) { nat_return_nil(c); return SIU_OK; }
        return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：同名文件已存在", path);
    }

    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：不是合法 UTF-8", path);
    wchar_t *p = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wcslen(w) + 1));
    if (!p) { siu_free(w); return nat_raise(c, SIU_E9000, "内存不足"); }
    wcscpy(p, w);
    siu_free(w);

    size_t L = wcslen(p);
    for (size_t i = 1; i <= L; i++) {
        if (i == L || p[i] == L'\\' || p[i] == L'/') {
            wchar_t save = p[i];
            p[i] = L'\0';
            /* 跳过单独的盘符 "C:" */
            bool skip = (i == 2 && p[1] == L':');
            if (!skip) {
                if (CreateDirectoryW(p, NULL)) {
                    /* 新建成功 */
                } else {
                    DWORD err = GetLastError();
                    if (err == ERROR_ALREADY_EXISTS) {
                        char *cur = w_to_utf8(p);
                        bool sub_dir = false;
                        DWORD e2 = 0;
                        int s2 = fs_stat(cur ? cur : path, &sub_dir, &e2);
                        siu_free(cur);
                        if (!(s2 == 1 && sub_dir)) {
                            siu_free(p);
                            return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：同名文件已存在", path);
                        }
                    } else {
                        siu_free(p);
                        return raise_path_err(c, path, err);
                    }
                }
            }
            p[i] = save;
        }
    }
    siu_free(p);
    nat_return_nil(c);
    return SIU_OK;
#else
    struct stat stb;
    if (stat(path, &stb) == 0) {
        if (S_ISDIR(stb.st_mode)) { nat_return_nil(c); return SIU_OK; }
        return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：同名文件已存在", path);
    }
    /* 递归：逐级 mkdir */
    char *tmp = siu_strdup(path);
    for (char *q = tmp + 1; *q; q++) {
        if (*q == '/') {
            char save = *q; *q = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                Status r = nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", path, strerror(errno));
                siu_free(tmp); return r;
            }
            *q = save;
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        Status r = nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", path, strerror(errno));
        siu_free(tmp); return r;
    }
    siu_free(tmp);
    nat_return_nil(c);
    return SIU_OK;
#endif
}

/* ---------- 93 remove（文件或空目录，不递归） ---------- */

static Status fn_fs_remove(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

#ifdef _WIN32
    bool is_dir = false;
    DWORD e = 0;
    int st = fs_stat(path, &is_dir, &e);
    if (st == 0) {
        return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：文件不存在", path);
    }
    if (st < 0) return raise_path_err(c, path, e);

    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：不是合法 UTF-8", path);
    bool ok = false;
    DWORD err = 0;
    if (is_dir) {
        /* 必须为空：列任意非 . .. 项 */
        size_t wlen = wcslen(w);
        wchar_t *pat = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wlen + 3));
        if (!pat) { siu_free(w); return nat_raise(c, SIU_E9000, "内存不足"); }
        wcscpy(pat, w);
        wcscpy(pat + wlen, L"\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pat, &fd);
        bool nonempty = false;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                    nonempty = true; break;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        siu_free(pat);
        if (nonempty) {
            siu_free(w);
            return nat_raise(c, SIU_E0604,
                             "目录 “%s” 非空：remove 不做递归删除", path);
        }
        ok = RemoveDirectoryW(w) != 0;
    } else {
        ok = DeleteFileW(w) != 0;
    }
    if (!ok) err = GetLastError();
    siu_free(w);
    if (!ok) return raise_path_err(c, path, err);
#else
    struct stat stb;
    if (stat(path, &stb) != 0) {
        return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：文件不存在", path);
    }
    if (S_ISDIR(stb.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
                    closedir(d);
                    return nat_raise(c, SIU_E0604, "目录 “%s” 非空：remove 不做递归删除", path);
                }
            }
            closedir(d);
        }
        if (rmdir(path) != 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", path, strerror(errno));
    } else {
        if (remove(path) != 0) return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：%s", path, strerror(errno));
    }
#endif
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- 94 rename ---------- */

static Status fn_fs_rename(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *sa, *sb;
    if (nat_get_str(c, 0, &sa) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &sb) != SIU_OK) return SIU_ERR;
    const char *old = sa->data;
    const char *newp = sb->data;

#ifdef _WIN32
    bool is_dir = false;
    DWORD e = 0;
    int st = fs_stat(old, &is_dir, &e);
    if (st == 0) {
        return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：文件不存在", old);
    }
    if (st < 0) return raise_path_err(c, old, e);

    wchar_t *wo = utf8_to_w(old);
    wchar_t *wn = utf8_to_w(newp);
    if (!wo || !wn) {
        siu_free(wo); siu_free(wn);
        return nat_raise(c, SIU_E0604, "路径不是合法 UTF-8");
    }
    BOOL ok = MoveFileW(wo, wn);
    DWORD err = ok ? 0 : GetLastError();
    siu_free(wo);
    siu_free(wn);
    if (!ok) {
        char *et = win_err_text(err);
        Status r = nat_raise(c, SIU_E0604,
                             "无法把 “%s” 改名为 “%s”：%s", old, newp, et ? et : "未知错误");
        siu_free(et);
        return r;
    }
#else
    if (access(old, F_OK) != 0) {
        return nat_raise(c, SIU_E0601, "无法读取文件 “%s”：文件不存在", old);
    }
    if (rename(old, newp) != 0) {
        return nat_raise(c, SIU_E0604, "无法把 “%s” 改名为 “%s”：%s",
                         old, newp, strerror(errno));
    }
#endif
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- 144 write_bytes（原子二进制写） ---------- */
/*
 * write_bytes(path, bytes) -> nil
 *  - path: str；bytes: list<int>，逐元素 0..255
 *  - 先全量校验所有元素，再写文件；任何越界都不触碰目标文件
 *  - 原子写：同目录临时文件 path + ".siutmp" -> 写满 -> 关闭 -> MoveFileExW 替换
 *  - 中途失败删除临时文件并 raise E0604（带系统错误原文）；目标已存在文件不被破坏
 *  - 下标按 0 基报（"第 0 个元素"），消息同时给下标与实际值
 */
static Status fn_fs_write_bytes(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *sp;
    List *bytes;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    if (nat_get_list(c, 1, &bytes) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

    /* 1) 全量校验 + 收集字节：任何元素越界时目标文件不得被创建/截断 */
    size_t n = bytes->len;
    unsigned char *buf = (unsigned char *)siu_malloc(n ? n : 1);
    if (!buf) return nat_raise(c, SIU_E9000, "内存不足");
    for (size_t i = 0; i < n; i++) {
        const Value *e = &bytes->items[i];
        if (e->type != V_INT) {
            siu_free(buf);
            return nat_raise(c, SIU_E0313,
                             "字节值必须是 0..255 的 int（第 %d 个元素 = %lld，实际类型 %s）",
                             (int)i, (long long)(e->type == V_INT ? e->as.i : 0),
                             vtype_name(e->type));
        }
        int64_t v = e->as.i;
        if (v < 0 || v > 255) {
            siu_free(buf);
            return nat_raise(c, SIU_E0313,
                             "字节值必须是 0..255 的 int（第 %d 个元素 = %lld）",
                             (int)i, (long long)v);
        }
        buf[i] = (unsigned char)v;
    }

#ifdef _WIN32
    /* 2) 构造同目录临时路径：path + ".siutmp"（UTF-8） */
    size_t plen = strlen(path);
    char *tmp = (char *)siu_malloc(plen + 8 + 1);
    if (!tmp) { siu_free(buf); return nat_raise(c, SIU_E9000, "内存不足"); }
    memcpy(tmp, path, plen);
    memcpy(tmp + plen, ".siutmp", 8);
    tmp[plen + 8] = '\0';

    wchar_t *wp = utf8_to_w(path);
    wchar_t *wt = utf8_to_w(tmp);
    if (!wp || !wt) {
        siu_free(buf); siu_free(tmp); siu_free(wp); siu_free(wt);
        return nat_raise(c, SIU_E0604, "路径 “%s” 不可用：不是合法 UTF-8", path);
    }

    /* 3) 写临时文件（二进制精确，不经 UTF-8 转换） */
    bool wrote = false;
    DWORD write_err = 0;
    FILE *f = _wfopen(wt, L"wb");
    if (f) {
        bool ok = true;
        if (n > 0 && fwrite(buf, 1, n, f) != n) ok = false;
        if (fclose(f) != 0) ok = false;
        wrote = ok;
        if (!ok) write_err = GetLastError();
    } else {
        write_err = GetLastError();
    }

    /* 4) 替换：MoveFileExW(REPLACE_EXISTING) */
    bool moved = false;
    DWORD move_err = 0;
    if (wrote) {
        if (MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING)) {
            moved = true;
        } else {
            move_err = GetLastError();
        }
    }

    if (!moved) {
        /* 清理临时文件；不得破坏已存在的目标 */
        DeleteFileW(wt);
        siu_free(wp);
        siu_free(wt);
        siu_free(buf);
        siu_free(tmp);
        DWORD e = wrote ? move_err : write_err;
        char *et = win_err_text(e);
        Status r = nat_raise(c, SIU_E0604,
                             "写入 “%s” 失败：%s",
                             path, et ? et : "未知错误");
        siu_free(et);
        return r;
    }

    siu_free(wp);
    siu_free(wt);
    siu_free(buf);
    siu_free(tmp);
#else
    /* POSIX 回退：最小实现（临时文件 + rename 原子替换）。
     * 本机构建不编译 Windows 分支；此处用 POSIX API 真正写盘。 */
    (void)path;
    size_t plen = strlen(path);
    char *tmp = (char *)siu_malloc(plen + 8 + 1);
    if (!tmp) { siu_free(buf); return nat_raise(c, SIU_E9000, "内存不足"); }
    memcpy(tmp, path, plen);
    memcpy(tmp + plen, ".siutmp", 8);
    tmp[plen + 8] = '\0';

    FILE *f = fopen(tmp, "wb");
    bool wrote = false;
    if (f) {
        bool ok = true;
        if (n > 0 && fwrite(buf, 1, n, f) != n) ok = false;
        if (fclose(f) != 0) ok = false;
        wrote = ok;
    }
    if (!wrote) {
        int e = errno;
        remove(tmp);
        siu_free(buf); siu_free(tmp);
        return nat_raise(c, SIU_E0604, "写入 “%s” 失败：%s", path, strerror(e));
    }
    if (rename(tmp, path) != 0) {
        int e = errno;
        remove(tmp);
        siu_free(buf); siu_free(tmp);
        return nat_raise(c, SIU_E0604, "写入 “%s” 失败：%s", path, strerror(e));
    }
    siu_free(buf); siu_free(tmp);
#endif
    nat_return_nil(c);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "fs", "read_text",  fn_fs_read_text,  1, 1, false, "read_text(path) -> str",        "str",     "raise:SIU-E0601", false, 85 },
    { "fs", "write_text", fn_fs_write_text, 2, 2, false, "write_text(path, s) -> nil",    "nil",     "raise:SIU-E0603", false, 86 },
    { "fs", "append_text",fn_fs_append_text,2, 2, false, "append_text(path, s) -> nil",   "nil",     "raise:SIU-E0603", false, 87 },
    { "fs", "exists",     fn_fs_exists,     1, 1, false, "exists(path) -> bool",          "bool",    "raise:SIU-E0604", false, 88 },
    { "fs", "is_file",    fn_fs_is_file,    1, 1, false, "is_file(path) -> bool",         "bool",    "raise:SIU-E0604", false, 89 },
    { "fs", "is_dir",     fn_fs_is_dir,     1, 1, false, "is_dir(path) -> bool",          "bool",    "raise:SIU-E0604", false, 90 },
    { "fs", "list_dir",   fn_fs_list_dir,   1, 1, false, "list_dir(path) -> list<str>",   "list",    "raise:SIU-E0604", false, 91 },
    { "fs", "mkdir",      fn_fs_mkdir,      1, 1, false, "mkdir(path) -> nil",            "nil",     "raise:SIU-E0604", false, 92 },
    { "fs", "remove",     fn_fs_remove,     1, 1, false, "remove(path) -> nil",           "nil",     "raise:SIU-E0604", false, 93 },
    { "fs", "rename",     fn_fs_rename,     2, 2, false, "rename(old, new) -> nil",       "nil",     "raise:SIU-E0604", false, 94 },
    { "fs", "write_bytes",fn_fs_write_bytes, 2, 2, false, "write_bytes(path, bytes) -> nil","nil",    "raise:SIU-E0313/E0604", false, 144 },
};

size_t mod_fs_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
