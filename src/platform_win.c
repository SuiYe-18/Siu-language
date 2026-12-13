/* platform_win.c - Windows platform abstraction implementation (docs/08 §6)
 *
 * This file is compiled only under _WIN32. Application code calls into this file through include/siu/platform.h.
 * Existing Win32 calls in mod_fs.c / mod_os.c / mod_env.c / mod_time.c are not modified;
 * refactoring them to plat_* is a follow-up cleanup item.
 */
#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "siu/platform.h"
#include "common.h"   /* siu_malloc/siu_free/siu_strdup - in src/, same directory as this file */

/* ------------------------------------------------------------------ */
/* Thread-local buffer for error text                                  */
/* ------------------------------------------------------------------ */

static _Thread_local char plat_err_buf[256];

static void plat_set_last_error(DWORD e) {
    wchar_t *wmsg = NULL;
    DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, e, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&wmsg, 0, NULL);
    if (n == 0 || wmsg == NULL) {
        snprintf(plat_err_buf, sizeof plat_err_buf, "Windows error code %lu",
                 (unsigned long)e);
        return;
    }
    size_t L = wcslen(wmsg);
    while (L > 0 && (wmsg[L-1] == L'\r' || wmsg[L-1] == L'\n' || wmsg[L-1] == L'.')) {
        wmsg[--L] = L'\0';
    }
    WideCharToMultiByte(CP_UTF8, 0, wmsg, -1,
                        plat_err_buf, (int)sizeof plat_err_buf, NULL, NULL);
    LocalFree(wmsg);
}

void plat_last_error_utf8(char *buf, size_t cap) {
    if (buf == NULL || cap == 0) return;
    buf[0] = '\0';
    strncat(buf, plat_err_buf, cap - 1);
}

/* ------------------------------------------------------------------ */
/* UTF-8 <-> wide helpers                                              */
/* ------------------------------------------------------------------ */

static wchar_t *utf8_to_w(const char *u8) {
    if (u8 == NULL) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)n);
    if (w == NULL) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, n);
    return w;
}

static char *w_to_utf8(const wchar_t *w) {
    if (w == NULL) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *u = (char *)siu_malloc((size_t)n);
    if (u == NULL) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL);
    return u;
}

/* ------------------------------------------------------------------ */
/* PlatFile                                                            */
/* ------------------------------------------------------------------ */

struct PlatFile {
    HANDLE h;
};

int plat_open_read(const char *path_utf8, PlatFile **out) {
    if (out == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    wchar_t *w = utf8_to_w(path_utf8);
    if (w == NULL) { plat_set_last_error(ERROR_INVALID_NAME); return -1; }
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    siu_free(w);
    if (h == INVALID_HANDLE_VALUE) {
        plat_set_last_error(GetLastError());
        return -1;
    }
    PlatFile *pf = (PlatFile *)siu_malloc(sizeof *pf);
    if (pf == NULL) { CloseHandle(h); plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    pf->h = h;
    *out = pf;
    return 0;
}

int plat_open_write(const char *path_utf8, bool append, PlatFile **out) {
    if (out == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    wchar_t *w = utf8_to_w(path_utf8);
    if (w == NULL) { plat_set_last_error(ERROR_INVALID_NAME); return -1; }
    DWORD disp = append ? OPEN_ALWAYS : CREATE_ALWAYS;
    DWORD access = GENERIC_WRITE;
    if (append) access |= FILE_APPEND_DATA;
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ, NULL,
                           disp, FILE_ATTRIBUTE_NORMAL, NULL);
    siu_free(w);
    if (h == INVALID_HANDLE_VALUE) {
        plat_set_last_error(GetLastError());
        return -1;
    }
    if (append) {
        SetFilePointer(h, 0, NULL, FILE_END);
    }
    PlatFile *pf = (PlatFile *)siu_malloc(sizeof *pf);
    if (pf == NULL) { CloseHandle(h); plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    pf->h = h;
    *out = pf;
    return 0;
}

int plat_close(PlatFile *f) {
    if (f == NULL) return 0;
    int rc = 0;
    if (f->h != INVALID_HANDLE_VALUE && f->h != NULL) {
        if (!CloseHandle(f->h)) { plat_set_last_error(GetLastError()); rc = -1; }
    }
    siu_free(f);
    return rc;
}

int plat_read_exact(PlatFile *f, void *buf, size_t n) {
    if (f == NULL || buf == NULL) return -1;
    size_t done = 0;
    while (done < n) {
        DWORD want = (DWORD)(n - done > 0xFFFFFFFFu ? 0xFFFFFFFFu : (n - done));
        DWORD got = 0;
        if (!ReadFile(f->h, (char *)buf + done, want, &got, NULL)) {
            plat_set_last_error(GetLastError());
            return -1;
        }
        if (got == 0) { plat_set_last_error(ERROR_HANDLE_EOF); return -1; }
        done += (size_t)got;
    }
    return 0;
}

int plat_write_all(PlatFile *f, const void *buf, size_t n) {
    if (f == NULL || buf == NULL) return -1;
    size_t done = 0;
    while (done < n) {
        DWORD want = (DWORD)(n - done > 0xFFFFFFFFu ? 0xFFFFFFFFu : (n - done));
        DWORD wrote = 0;
        if (!WriteFile(f->h, (const char *)buf + done, want, &wrote, NULL)) {
            plat_set_last_error(GetLastError());
            return -1;
        }
        if (wrote == 0) { plat_set_last_error(ERROR_WRITE_FAULT); return -1; }
        done += (size_t)wrote;
    }
    return 0;
}

int plat_read_all(const char *path_utf8, char **out, size_t *out_len) {
    if (out == NULL || out_len == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    *out_len = 0;
    PlatFile *f = NULL;
    if (plat_open_read(path_utf8, &f) != 0) return -1;

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f->h, &sz) || sz.QuadPart < 0) {
        plat_set_last_error(GetLastError());
        plat_close(f);
        return -1;
    }
    /* Allocate 1 extra byte for the NUL; rejecting files over SIU_MAX_SOURCE_BYTES is checked by the caller */
    char *buf = (char *)siu_malloc((size_t)sz.QuadPart + 1);
    if (buf == NULL) { plat_set_last_error(ERROR_OUTOFMEMORY); plat_close(f); return -1; }
    if (sz.QuadPart > 0) {
        if (plat_read_exact(f, buf, (size_t)sz.QuadPart) != 0) {
            siu_free(buf);
            plat_close(f);
            return -1;
        }
    }
    buf[sz.QuadPart] = '\0';
    plat_close(f);
    *out = buf;
    *out_len = (size_t)sz.QuadPart;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Metadata                                                            */
/* ------------------------------------------------------------------ */

int plat_stat_size(const char *path_utf8, int64_t *out_size) {
    if (path_utf8 == NULL || out_size == NULL) return -1;
    wchar_t *w = utf8_to_w(path_utf8);
    if (w == NULL) { plat_set_last_error(ERROR_INVALID_NAME); return -1; }
    WIN32_FILE_ATTRIBUTE_DATA data;
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &data);
    siu_free(w);
    if (!ok) { plat_set_last_error(GetLastError()); return -1; }
    LARGE_INTEGER sz;
    sz.LowPart = data.nFileSizeLow;
    sz.HighPart = data.nFileSizeHigh;
    *out_size = (int64_t)sz.QuadPart;
    return 0;
}

int plat_is_dir(const char *path_utf8, bool *out) {
    if (path_utf8 == NULL || out == NULL) return -1;
    *out = false;
    wchar_t *w = utf8_to_w(path_utf8);
    if (w == NULL) { plat_set_last_error(ERROR_INVALID_NAME); return -1; }
    DWORD attr = GetFileAttributesW(w);
    siu_free(w);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return 0;
        plat_set_last_error(e);
        return -1;
    }
    *out = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return 0;
}

char plat_path_sep(void) {
    return '\\';
}

int plat_norm_path(const char *path_utf8, char *buf, size_t cap) {
    if (path_utf8 == NULL || buf == NULL || cap == 0) return -1;
    /* Lexical normalization: both \ and / are treated as separators; duplicates merged; . and .. resolved */
    char tmp[4096];
    size_t i = 0, j = 0;
    bool is_abs = false;
    /* Drive letter detection: "X:" */
    if (path_utf8[0] != '\0' && path_utf8[1] == ':' &&
        ((path_utf8[0] >= 'A' && path_utf8[0] <= 'Z') ||
         (path_utf8[0] >= 'a' && path_utf8[0] <= 'z'))) {
        tmp[j++] = (char)path_utf8[0];
        tmp[j++] = ':';
        i = 2;
        is_abs = true;
    } else if (path_utf8[0] == '/' || path_utf8[0] == '\\') {
        tmp[j++] = '\\';
        i = 1;
        is_abs = true;
    }
    while (i < sizeof tmp - 1 && path_utf8[i] != '\0') {
        /* Skip separators and repeats */
        if (path_utf8[i] == '/' || path_utf8[i] == '\\') { i++; continue; }
        /* Read one path component */
        size_t start = i;
        while (path_utf8[i] != '\0' && path_utf8[i] != '/' && path_utf8[i] != '\\') i++;
        size_t len = i - start;
        if (len == 1 && path_utf8[start] == '.') {
            continue;
        } else if (len == 2 && path_utf8[start] == '.' && path_utf8[start+1] == '.') {
            /* Back up one component */
            if (j > 0) {
                /* Move back to after the previous separator */
                if (j >= 2 && tmp[j-1] != '\\') {
                    /* Find the previous separator */
                    size_t k = j;
                    while (k > 0 && tmp[k-1] != '\\') k--;
                    j = k;
                } else if (j == 2 && tmp[1] == ':') {
                    /* Drive root, do not back up */
                }
            }
            continue;
        } else {
            if (j > 0 && tmp[j-1] != '\\') tmp[j++] = '\\';
            if (j + len >= sizeof tmp) { tmp[0] = '\0'; return -1; }
            memcpy(tmp + j, path_utf8 + start, len);
            j += len;
        }
    }
    tmp[j] = '\0';
    int out = snprintf(buf, cap, "%s", tmp);
    (void)is_abs;
    return out;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

#define EPOCH_1601_TO_1970_100NS (116444736000000000ULL)

int plat_now_utc_iso(char *buf, size_t cap) {
    if (buf == NULL || cap < 21) return -1;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&ft, &st)) {
        plat_set_last_error(GetLastError());
        return -1;
    }
    int r = snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                     (int)st.wYear, (int)st.wMonth, (int)st.wDay,
                     (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
    if (r < 0 || (size_t)r >= cap) return -1;
    return 0;
}

int64_t plat_monotonic_ms(void) {
    LARGE_INTEGER cnt, freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0 ||
        !QueryPerformanceCounter(&cnt)) {
        /* Fallback: GetTickCount returns milliseconds */
        return (int64_t)GetTickCount();
    }
    return (int64_t)((cnt.QuadPart * 1000LL) / freq.QuadPart);
}

/* ------------------------------------------------------------------ */
/* Process                                                             */
/* ------------------------------------------------------------------ */

int64_t plat_pid(void) {
    return (int64_t)GetCurrentProcessId();
}

const char *plat_platform_name(void) {
    return "windows";
}

const char *plat_arch_name(void) {
#if defined(_M_ARM64) || defined(__aarch64__)
    return "arm64";
#elif defined(_M_X64) || defined(__x86_64__) || defined(_M_AMD64)
    return "x86_64";
#elif defined(_M_IX86) || defined(_M_IX86)
    return "x86";
#else
    return "unknown";
#endif
}

/* ------------------------------------------------------------------ */
/* run_capture                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    HANDLE pipe;
    char  *data;
    size_t len;
    size_t cap;
} PipeBuf;

static DWORD WINAPI pipe_collect(LPVOID arg) {
    PipeBuf *pb = (PipeBuf *)arg;
    char tmp[4096];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(pb->pipe, tmp, sizeof tmp, &n, NULL)) break;
        if (n == 0) break;
        if (pb->len + n + 1 > pb->cap) {
            size_t nc = pb->cap ? pb->cap * 2 : 8192;
            while (nc < pb->len + n + 1) nc *= 2;
            char *nd = (char *)siu_realloc(pb->data, nc);
            if (nd == NULL) break;
            pb->data = nd;
            pb->cap = nc;
        }
        memcpy(pb->data + pb->len, tmp, n);
        pb->len += n;
        pb->data[pb->len] = '\0';
    }
    return 0;
}

int plat_run_capture(const char *cmd,
                     char **out_stdout, char **out_stderr,
                     int64_t *out_code, char **out_error) {
    if (cmd == NULL || out_stdout == NULL || out_stderr == NULL ||
        out_code == NULL || out_error == NULL) return -1;
    *out_stdout = siu_strdup("");
    *out_stderr = siu_strdup("");
    *out_error = NULL;
    *out_code = -1;
    if (*out_stdout == NULL || *out_stderr == NULL) {
        plat_set_last_error(ERROR_OUTOFMEMORY);
        return -1;
    }

    wchar_t *wcmd = utf8_to_w(cmd);
    if (wcmd == NULL) { *out_code = -1; *out_error = siu_strdup("failed to convert command line to wide characters"); return 0; }
    size_t need = wcslen(L"cmd /c ") + wcslen(wcmd) + 1;
    wchar_t *cmdline = (wchar_t *)siu_malloc(sizeof(wchar_t) * need);
    if (cmdline == NULL) { siu_free(wcmd); plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    wcscpy(cmdline, L"cmd /c ");
    wcscat(cmdline, wcmd);
    siu_free(wcmd);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) {
        DWORD e = GetLastError();
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        siu_free(cmdline);
        char eb[128];
        snprintf(eb, sizeof eb, "CreatePipe failed: %lu", (unsigned long)e);
        *out_error = siu_strdup(eb);
        return 0;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof pi);

    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                             0, NULL, NULL, &si, &pi);
    siu_free(cmdline);
    CloseHandle(out_w); out_w = NULL;
    CloseHandle(err_w); err_w = NULL;

    if (!ok) {
        DWORD e = GetLastError();
        CloseHandle(out_r);
        CloseHandle(err_r);
        char eb[160];
        snprintf(eb, sizeof eb, "CreateProcess failed: %lu", (unsigned long)e);
        *out_error = siu_strdup(eb);
        return 0;
    }

    PipeBuf ro, re;
    ro.pipe = out_r; ro.data = NULL; ro.len = 0; ro.cap = 0;
    re.pipe = err_r; re.data = NULL; re.len = 0; re.cap = 0;
    HANDLE th[2];
    th[0] = CreateThread(NULL, 0, pipe_collect, &ro, 0, NULL);
    th[1] = CreateThread(NULL, 0, pipe_collect, &re, 0, NULL);
    if (th[0] && th[1]) WaitForMultipleObjects(2, th, TRUE, INFINITE);
    if (th[0]) CloseHandle(th[0]);
    if (th[1]) CloseHandle(th[1]);
    CloseHandle(out_r);
    CloseHandle(err_r);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    siu_free(*out_stdout);
    siu_free(*out_stderr);
    *out_stdout = ro.data ? ro.data : siu_strdup("");
    *out_stderr = re.data ? re.data : siu_strdup("");
    *out_code = (int64_t)ec;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Environment variables                                              */
/* ------------------------------------------------------------------ */

int plat_env_get(const char *name, char **out) {
    if (name == NULL || out == NULL) return -1;
    *out = NULL;
    wchar_t *wn = utf8_to_w(name);
    if (wn == NULL) { plat_set_last_error(ERROR_INVALID_NAME); return -1; }
    DWORD n = GetEnvironmentVariableW(wn, NULL, 0);
    if (n == 0) { siu_free(wn); return 0; /* unset, *out=NULL */ }
    wchar_t *wb = (wchar_t *)siu_malloc(sizeof(wchar_t) * n);
    if (wb == NULL) { siu_free(wn); plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    DWORD got = GetEnvironmentVariableW(wn, wb, n);
    siu_free(wn);
    if (got == 0 || got >= n) { siu_free(wb); return 0; }
    char *u = w_to_utf8(wb);
    siu_free(wb);
    if (u == NULL) { plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    *out = u;
    return 0;
}

int plat_env_set(const char *name, const char *value) {
    if (name == NULL || value == NULL) return -1;
    wchar_t *wn = utf8_to_w(name);
    wchar_t *wv = utf8_to_w(value);
    if (wn == NULL || wv == NULL) {
        siu_free(wn); siu_free(wv);
        plat_set_last_error(ERROR_INVALID_NAME);
        return -1;
    }
    BOOL ok = SetEnvironmentVariableW(wn, wv);
    siu_free(wn); siu_free(wv);
    if (!ok) { plat_set_last_error(GetLastError()); return -1; }
    return 0;
}

bool plat_env_has(const char *name) {
    if (name == NULL) return false;
    wchar_t *wn = utf8_to_w(name);
    if (wn == NULL) return false;
    DWORD n = GetEnvironmentVariableW(wn, NULL, 0);
    siu_free(wn);
    return n != 0;
}

/* ------------------------------------------------------------------ */
/* stdio                                                               */
/* ------------------------------------------------------------------ */

FILE *plat_get_stdout(void) { return stdout; }
FILE *plat_get_stderr(void) { return stderr; }

/* ------------------------------------------------------------------ */
/* argv                                                                */
/* ------------------------------------------------------------------ */

static char **plat_argv_store = NULL;
static int    plat_argc_store = 0;

int plat_set_argv(int argc, char **argv) {
    plat_argc_store = 0;
    if (plat_argv_store != NULL) {
        for (int i = 0; i < plat_argc_store; i++) siu_free(plat_argv_store[i]);
        siu_free(plat_argv_store);
        plat_argv_store = NULL;
    }
    if (argc <= 0 || argv == NULL) return 0;
    plat_argv_store = (char **)siu_malloc(sizeof(char *) * (size_t)argc);
    if (plat_argv_store == NULL) { plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    for (int i = 0; i < argc; i++) {
        plat_argv_store[i] = siu_strdup(argv[i] ? argv[i] : "");
        if (plat_argv_store[i] == NULL) { plat_set_last_error(ERROR_OUTOFMEMORY); return -1; }
    }
    plat_argc_store = argc;
    return 0;
}

int plat_argc(void) { return plat_argc_store; }

const char *plat_argv(int i) {
    if (i < 0 || i >= plat_argc_store) return "";
    return plat_argv_store[i] ? plat_argv_store[i] : "";
}

#endif /* _WIN32 */
