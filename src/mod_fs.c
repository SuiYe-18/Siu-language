/* Siu fs module (docs/04 §8, doc_row 85..94; plus doc_row 144 = write_bytes)
 *  85 fs.read_text(path) -> str        UTF-8 read; missing or unreadable -> E0601 (the note carries the raw system error)
 *  86 fs.write_text(path, s) -> nil    overwrite with UTF-8; failure E0603
 *  87 fs.append_text(path, s) -> nil   append; creates the file if missing; failure E0603
 *  88 fs.exists(path) -> bool          returns false when missing; invalid path or permission anomaly -> E0604
 *  89 fs.is_file(path) -> bool         returns false when missing
 *  90 fs.is_dir(path) -> bool          returns false when missing
 *  91 fs.list_dir(path) -> list<str>   returns names only, in lexicographic order; not a directory -> E0604
 *  92 fs.mkdir(path) -> nil            creates recursively; an existing directory is not an error; an existing file -> E0604
 *  93 fs.remove(path) -> nil           removes a file or an empty directory; a non-empty directory -> E0604 (no recursion)
 *  94 fs.rename(old, new) -> nil       rename/move within one volume; a cross-volume move fails -> E0604 (with the system reason)
 * 144 fs.write_bytes(path, bytes) -> nil exact binary write; validate everything first, then write atomically; out of range E0313, failure E0604
 *
 * Internally every path is UTF-8; on Windows MultiByteToWideChar(CP_UTF8) plus the Win32 API.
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
#include <sys/statvfs.h>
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
    /* The Win32 file API always uses backslashes */
    for (wchar_t *q = w; *q; q++) if (*q == L'/') *q = L'\\';

    /* Very long paths get an automatic extended-length prefix (the Win32 default MAX_PATH=260 limitation).
     * Only absolute paths with a drive letter get it; UNC paths and paths already carrying the prefix are left alone. */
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

/* Raw system error text (UTF-8, siu_free) */
static char *win_err_text(DWORD e) {
    wchar_t *msg = NULL;
    DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&msg, 0, NULL);
    if (n == 0 || !msg) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "error code %lu", (unsigned long)e);
        return siu_strdup(tmp);
    }
    size_t L = wcslen(msg);
    while (L > 0 && (msg[L - 1] == L'\r' || msg[L - 1] == L'\n' || msg[L - 1] == L'.')) {
        msg[--L] = L'\0';
    }
    char *u = w_to_utf8(msg);
    LocalFree(msg);
    return u ? u : siu_strdup("unknown system error");
}

/* Returns: 1=exists; 0=missing; -1=exception (*err_out carries GetLastError) */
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

/* Raise E0604 with the raw system text in the message */
static Status raise_path_err(NativeCall *c, const char *path, DWORD e) {
    char *et = win_err_text(e);
    Status r = nat_raise(c, SIU_E0604, "path '%s' is unusable: %s",
                         path, et ? et : "unknown error");
    siu_free(et);
    return r;
}

#else  /* ---- minimal POSIX fallback (not compiled by this build; kept only for cross-platform shape) ---- */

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
    if (!w) return nat_raise(c, SIU_E0601, "cannot read file '%s': the path is not valid UTF-8", path);
    FILE *f = _wfopen(w, L"rb");
    siu_free(w);
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) {
#ifdef _WIN32
        /* docs/04 row 85: missing and unreadable both map to E0601 (the note carries the raw system error) */
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0601, "cannot read file '%s': %s",
                             path, et ? et : "unknown error");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0601, "cannot read file '%s': %s", path, strerror(errno));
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
        return nat_raise(c, SIU_E0602, "failed to read '%s': %s",
                         path, oom ? "out of memory" : strerror(errno));
    }

    /* Skip the UTF-8 BOM */
    const char *d = sb_cstr(&sb);
    size_t len = sb.len;
    size_t off = 0;
    if (len >= 3 && (unsigned char)d[0] == 0xEF &&
        (unsigned char)d[1] == 0xBB && (unsigned char)d[2] == 0xBF) {
        off = 3;
    }
    Value r = v_str(d + off);
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, r);
    return SIU_OK;
}

/* ---------- 86 write_text / 87 append_text ---------- */

static Status fs_write_bytes(NativeCall *c, const char *path,
                             const char *data, size_t dlen, bool append) {
#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0603, "failed to write '%s': the path is not valid UTF-8", path);
    FILE *f = _wfopen(w, append ? L"ab" : L"wb");
    siu_free(w);
#else
    FILE *f = fopen(path, append ? "ab" : "wb");
#endif
    if (!f) {
#ifdef _WIN32
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0603, "failed to write '%s': %s", path, et ? et : "unknown error");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0603, "failed to write '%s': %s", path, strerror(errno));
#endif
    }
    bool ok = true;
    if (dlen > 0 && fwrite(data, 1, dlen, f) != dlen) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
#ifdef _WIN32
        char *et = win_err_text(GetLastError());
        Status r = nat_raise(c, SIU_E0603, "failed to write '%s': %s", path, et ? et : "unknown error");
        siu_free(et);
        return r;
#else
        return nat_raise(c, SIU_E0603, "failed to write '%s': %s", path, strerror(errno));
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
    if (r < 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", sp->data, strerror(e));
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
    if (r < 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", sp->data, strerror(e));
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
    if (r < 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", sp->data, strerror(e));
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
    if (!w) return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    size_t wlen = wcslen(w);
    while (wlen > 0 && (w[wlen - 1] == L'\\' || w[wlen - 1] == L'/')) w[--wlen] = L'\0';
    wchar_t *pat = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wlen + 3));
    if (!pat) { siu_free(w); return nat_raise(c, SIU_E9000, "out of memory"); }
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
            return nat_raise(c, SIU_E0604, "path '%s' is not a directory", path);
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
                return nat_raise(c, SIU_E9000, "out of memory");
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
                    return nat_raise(c, SIU_E9000, "out of memory");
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
        return nat_raise(c, SIU_E9000, "out of memory");
    }
    for (size_t k = 0; k < nnames; k++) {
        Value item = v_str(names[k]);
        siu_free(names[k]);
        if (item.type == V_NIL || !list_push(l, item)) {
            if (item.type != V_NIL) value_release(item);
            list_release(l);
            for (size_t k2 = k + 1; k2 < nnames; k2++) siu_free(names[k2]);
            siu_free(names);
            return nat_raise(c, SIU_E9000, "out of memory");
        }
    }
    siu_free(names);
    nat_return(c, v_list(l));
    return SIU_OK;
#else
    DIR *d = opendir(path);
    if (!d) {
        if (errno == ENOTDIR) return nat_raise(c, SIU_E0604, "path '%s' is not a directory", path);
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
    }
    List *l = list_new();
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (!list_push(l, v_str(ent->d_name))) { closedir(d); list_release(l); return nat_raise(c, SIU_E9000, "out of memory"); }
    }
    closedir(d);
    /* Sort again under POSIX */
    /* Simple bubble sort (directory entry counts are small) */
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

/* ---------- 92 mkdir (recursive) ---------- */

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
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: a file with that name already exists", path);
    }

    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    wchar_t *p = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wcslen(w) + 1));
    if (!p) { siu_free(w); return nat_raise(c, SIU_E9000, "out of memory"); }
    wcscpy(p, w);
    siu_free(w);

    size_t L = wcslen(p);
    for (size_t i = 1; i <= L; i++) {
        if (i == L || p[i] == L'\\' || p[i] == L'/') {
            wchar_t save = p[i];
            p[i] = L'\0';
            /* Skip a bare drive letter such as "C:" */
            bool skip = (i == 2 && p[1] == L':');
            if (!skip) {
                if (CreateDirectoryW(p, NULL)) {
                    /* Created successfully */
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
                            return nat_raise(c, SIU_E0604, "path '%s' is unusable: a file with that name already exists", path);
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
                            return nat_raise(c, SIU_E0604, "path '%s' is unusable: a file with that name already exists", path);
    }
    /* Recursive: mkdir one level at a time */
    char *tmp = siu_strdup(path);
    for (char *q = tmp + 1; *q; q++) {
        if (*q == '/') {
            char save = *q; *q = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                Status r = nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
                siu_free(tmp); return r;
            }
            *q = save;
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                Status r = nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
        siu_free(tmp); return r;
    }
    siu_free(tmp);
    nat_return_nil(c);
    return SIU_OK;
#endif
}

/* ---------- 93 remove (file or empty directory, no recursion) ---------- */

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
        return nat_raise(c, SIU_E0601, "cannot read file '%s': the file does not exist", path);
    }
    if (st < 0) return raise_path_err(c, path, e);

    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    bool ok = false;
    DWORD err = 0;
    if (is_dir) {
        /* It must be empty: list any entry other than . and .. */
        size_t wlen = wcslen(w);
        wchar_t *pat = (wchar_t *)siu_malloc(sizeof(wchar_t) * (wlen + 3));
        if (!pat) { siu_free(w); return nat_raise(c, SIU_E9000, "out of memory"); }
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
                             "directory '%s' is not empty: remove does not delete recursively", path);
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
        return nat_raise(c, SIU_E0601, "cannot read file '%s': the file does not exist", path);
    }
    if (S_ISDIR(stb.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
                    closedir(d);
                    return nat_raise(c, SIU_E0604, "directory '%s' is not empty: remove does not delete recursively", path);
                }
            }
            closedir(d);
        }
        if (rmdir(path) != 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
    } else {
        if (remove(path) != 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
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
        return nat_raise(c, SIU_E0601, "cannot read file '%s': the file does not exist", old);
    }
    if (st < 0) return raise_path_err(c, old, e);

    wchar_t *wo = utf8_to_w(old);
    wchar_t *wn = utf8_to_w(newp);
    if (!wo || !wn) {
        siu_free(wo); siu_free(wn);
        return nat_raise(c, SIU_E0604, "the path is not valid UTF-8");
    }
    BOOL ok = MoveFileW(wo, wn);
    DWORD err = ok ? 0 : GetLastError();
    siu_free(wo);
    siu_free(wn);
    if (!ok) {
        char *et = win_err_text(err);
        Status r = nat_raise(c, SIU_E0604,
                             "cannot rename '%s' to '%s': %s", old, newp, et ? et : "unknown error");
        siu_free(et);
        return r;
    }
#else
    if (access(old, F_OK) != 0) {
        return nat_raise(c, SIU_E0601, "cannot read file '%s': the file does not exist", old);
    }
    if (rename(old, newp) != 0) {
        return nat_raise(c, SIU_E0604, "cannot rename '%s' to '%s': %s",
                         old, newp, strerror(errno));
    }
#endif
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- 144 write_bytes (atomic binary write) ---------- */
/*
 * write_bytes(path, bytes) -> nil
 *  - path: str; bytes: list<int>, each element 0..255
 *  - validate every element first, then write; no out-of-range value ever touches the target file
 *  - atomic write: a temporary file path + ".siutmp" in the same directory -> fully written -> closed -> MoveFileExW replaces it
 *  - on a mid-way failure delete the temporary file and raise E0604 (with the raw system text); the existing target file is never damaged
 *  - indices are 0-based ("element 0"), and the message carries both the index and the actual value
 */
static Status fn_fs_write_bytes(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *sp;
    List *bytes;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    if (nat_get_list(c, 1, &bytes) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

    /* 1) Validate everything and collect the bytes: no out-of-range element may create or truncate the target file */
    size_t n = bytes->len;
    unsigned char *buf = (unsigned char *)siu_malloc(n ? n : 1);
    if (!buf) return nat_raise(c, SIU_E9000, "out of memory");
    for (size_t i = 0; i < n; i++) {
        const Value *e = &bytes->items[i];
        if (e->type != V_INT) {
            siu_free(buf);
            return nat_raise(c, SIU_E0313,
                             "byte values must be ints in 0..255 (element %d = %lld, actual type %s)",
                             (int)i, (long long)(e->type == V_INT ? e->as.i : 0),
                             vtype_name(e->type));
        }
        int64_t v = e->as.i;
        if (v < 0 || v > 255) {
            siu_free(buf);
            return nat_raise(c, SIU_E0313,
                             "byte values must be ints in 0..255 (element %d = %lld)",
                             (int)i, (long long)v);
        }
        buf[i] = (unsigned char)v;
    }

#ifdef _WIN32
    /* 2) Build a temporary path in the same directory: path + ".siutmp" (UTF-8) */
    size_t plen = strlen(path);
    char *tmp = (char *)siu_malloc(plen + 8 + 1);
    if (!tmp) { siu_free(buf); return nat_raise(c, SIU_E9000, "out of memory"); }
    memcpy(tmp, path, plen);
    memcpy(tmp + plen, ".siutmp", 8);
    tmp[plen + 8] = '\0';

    wchar_t *wp = utf8_to_w(path);
    wchar_t *wt = utf8_to_w(tmp);
    if (!wp || !wt) {
        siu_free(buf); siu_free(tmp); siu_free(wp); siu_free(wt);
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    }

    /* 3) Write the temporary file (exact binary, no UTF-8 conversion) */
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

    /* 4) Replace: MoveFileExW(REPLACE_EXISTING) */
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
        /* Clean up the temporary file; the existing target must not be damaged */
        DeleteFileW(wt);
        siu_free(wp);
        siu_free(wt);
        siu_free(buf);
        siu_free(tmp);
        DWORD e = wrote ? move_err : write_err;
        char *et = win_err_text(e);
        Status r = nat_raise(c, SIU_E0604,
                             "failed to write '%s': %s",
                             path, et ? et : "unknown error");
        siu_free(et);
        return r;
    }

    siu_free(wp);
    siu_free(wt);
    siu_free(buf);
    siu_free(tmp);
#else
    /* POSIX fallback: a minimal implementation (temporary file + atomic rename).
     * This build does not compile the Windows branch; this one really writes to disk through the POSIX API. */
    (void)path;
    size_t plen = strlen(path);
    char *tmp = (char *)siu_malloc(plen + 8 + 1);
    if (!tmp) { siu_free(buf); return nat_raise(c, SIU_E9000, "out of memory"); }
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
        return nat_raise(c, SIU_E0604, "failed to write '%s': %s", path, strerror(e));
    }
    if (rename(tmp, path) != 0) {
        int e = errno;
        remove(tmp);
        siu_free(buf); siu_free(tmp);
        return nat_raise(c, SIU_E0604, "failed to write '%s': %s", path, strerror(e));
    }
    siu_free(buf); siu_free(tmp);
#endif
    nat_return_nil(c);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 147 size / 148 disk_free / 149 disk_total                          */
/* ------------------------------------------------------------------ */

/* Disk usage of the volume that holds path; a file path resolves to its parent. */
static Status fs_disk_usage(NativeCall *c, const char *path, const Str *sp, int64_t *total, int64_t *free_bytes) {
#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    bool is_dir = false;
    DWORD se = 0;
    int st = fs_stat(path, &is_dir, &se);
    if (st == 0) { siu_free(w); return raise_path_err(c, path, se); }
    if (st < 0) { siu_free(w); return raise_path_err(c, path, se); }
    if (!is_dir) {
        /* GetDiskFreeSpaceExW takes a directory; cut the last separator off the file path. */
        size_t n = wcslen(w);
        while (n > 0 && w[n - 1] != L'\\' && w[n - 1] != L'/') n--;
        while (n > 0 && (w[n - 1] == L'\\' || w[n - 1] == L'/')) n--;
        if (n > 0) w[n] = L'\0';
    }
    ULARGE_INTEGER avail, tot, totfree;
    if (!GetDiskFreeSpaceExW(w, &avail, &tot, &totfree)) {
        DWORD e = GetLastError();
        siu_free(w);
        return raise_path_err(c, path, e);
    }
    siu_free(w);
    *total = (int64_t)tot.QuadPart;
    *free_bytes = (int64_t)avail.QuadPart;
    (void)sp;
    return SIU_OK;
#else
    char dir[4096];
    size_t plen = strlen(path);
    if (plen >= sizeof dir) plen = sizeof dir - 1;
    memcpy(dir, path, plen);
    dir[plen] = '\0';
    struct stat st;
    if (stat(dir, &st) == 0 && !S_ISDIR(st.st_mode)) {
        size_t n = strlen(dir);
        while (n > 0 && dir[n - 1] != '/') n--;
        while (n > 0 && dir[n - 1] == '/') n--;
        if (n > 0) dir[n] = '\0';
    }
    struct statvfs vfs;
    if (statvfs(dir, &vfs) != 0) {
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
    }
    *total = (int64_t)vfs.f_blocks * (int64_t)vfs.f_frsize;
    *free_bytes = (int64_t)vfs.f_bavail * (int64_t)vfs.f_frsize;
    (void)sp;
    return SIU_OK;
#endif
}

static Status fn_fs_size(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    const char *path = sp->data;

#ifdef _WIN32
    wchar_t *w = utf8_to_w(path);
    if (!w) return nat_raise(c, SIU_E0604, "path '%s' is unusable: not valid UTF-8", path);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &fa)) {
        DWORD e = GetLastError();
        siu_free(w);
        return raise_path_err(c, path, e);
    }
    siu_free(w);
    if ((fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: it is a directory, size applies to files", path);
    }
    int64_t size = ((int64_t)fa.nFileSizeHigh << 32) | (int64_t)fa.nFileSizeLow;
    nat_return(c, v_int(size));
    return SIU_OK;
#else
    struct stat st;
    if (stat(path, &st) != 0) return nat_raise(c, SIU_E0604, "path '%s' is unusable: %s", path, strerror(errno));
    if (S_ISDIR(st.st_mode)) {
        return nat_raise(c, SIU_E0604, "path '%s' is unusable: it is a directory, size applies to files", path);
    }
    nat_return(c, v_int((int64_t)st.st_size));
    return SIU_OK;
#endif
}

static Status fn_fs_disk_free(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    int64_t total = 0, avail = 0;
    Status r = fs_disk_usage(c, sp->data, sp, &total, &avail);
    if (r != SIU_OK) return r;
    nat_return(c, v_int(avail));
    return SIU_OK;
}

static Status fn_fs_disk_total(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *sp;
    if (nat_get_str(c, 0, &sp) != SIU_OK) return SIU_ERR;
    int64_t total = 0, avail = 0;
    Status r = fs_disk_usage(c, sp->data, sp, &total, &avail);
    if (r != SIU_OK) return r;
    nat_return(c, v_int(total));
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
    { "fs", "size",       fn_fs_size,      1, 1, false, "size(path) -> int",           "int",    "raise:SIU-E0604", false, 147 },
    { "fs", "disk_free",  fn_fs_disk_free, 1, 1, false, "disk_free(path) -> int",      "int",    "raise:SIU-E0604", false, 148 },
    { "fs", "disk_total", fn_fs_disk_total,1, 1, false, "disk_total(path) -> int",     "int",    "raise:SIU-E0604", false, 149 },
};

size_t mod_fs_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
