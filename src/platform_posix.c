/* platform_posix.c - POSIX platform abstraction layer (docs/08 §6 porting list)
 *
 * This file is compiled only under !defined(_WIN32); under _WIN32 it is an empty translation unit.
 * Behavior reference: src/platform_win.c. Error code semantics are documented in the include/siu/platform.h comments.
 *
 * Note: this file does not #include diag.h directly; errno is written into a thread-local buffer and mapped to SIU-E* by the application layer.
 */
#if !defined(_WIN32)

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>

#include "siu/platform.h"
#include "common.h"   /* siu_malloc/siu_realloc/siu_free/siu_strdup - same as platform_win.c */

/* ------------------------------------------------------------------ */
/* Thread-local buffer for error text                                  */
/* ------------------------------------------------------------------ */

static __thread char plat_err_buf[256];

static void plat_set_last_error(int e) {
    plat_err_buf[0] = '\0';
#if defined(__GLIBC__)
    /* GNU strerror_r returns char*, and may return a static string. */
    char *msg = strerror_r(e, plat_err_buf, sizeof plat_err_buf);
    if (msg != NULL && msg != plat_err_buf) {
        snprintf(plat_err_buf, sizeof plat_err_buf, "%s", msg);
    }
#else
    /* XSI strerror_r returns int. */
    int rc = strerror_r(e, plat_err_buf, sizeof plat_err_buf);
    (void)rc;
#endif
}

void plat_last_error_utf8(char *buf, size_t cap) {
    if (buf == NULL || cap == 0) return;
    buf[0] = '\0';
    strncat(buf, plat_err_buf, cap - 1);
}

/* ------------------------------------------------------------------ */
/* PlatFile                                                            */
/* ------------------------------------------------------------------ */

struct PlatFile {
    int fd;
};

int plat_open_read(const char *path_utf8, PlatFile **out) {
    if (out == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    int fd = open(path_utf8, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { plat_set_last_error(errno); return -1; }
    PlatFile *pf = (PlatFile *)siu_malloc(sizeof *pf);
    if (pf == NULL) { close(fd); plat_set_last_error(ENOMEM); return -1; }
    pf->fd = fd;
    *out = pf;
    return 0;
}

int plat_open_write(const char *path_utf8, bool append, PlatFile **out) {
    if (out == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC;
    flags |= append ? O_APPEND : O_TRUNC;
    int fd = open(path_utf8, flags, 0644);
    if (fd < 0) { plat_set_last_error(errno); return -1; }
    PlatFile *pf = (PlatFile *)siu_malloc(sizeof *pf);
    if (pf == NULL) { close(fd); plat_set_last_error(ENOMEM); return -1; }
    pf->fd = fd;
    *out = pf;
    return 0;
}

int plat_close(PlatFile *f) {
    if (f == NULL) return 0;
    int rc = 0;
    if (f->fd >= 0) {
        if (close(f->fd) != 0) { plat_set_last_error(errno); rc = -1; }
    }
    siu_free(f);
    return rc;
}

int plat_read_exact(PlatFile *f, void *buf, size_t n) {
    if (f == NULL || buf == NULL) return -1;
    size_t done = 0;
    while (done < n) {
        ssize_t got = read(f->fd, (char *)buf + done, n - done);
        if (got > 0) { done += (size_t)got; continue; }
        if (got == 0) { plat_set_last_error(0); return -1; /* EOF = short read */ }
        if (errno == EINTR) continue;
        plat_set_last_error(errno);
        return -1;
    }
    return 0;
}

int plat_write_all(PlatFile *f, const void *buf, size_t n) {
    if (f == NULL || buf == NULL) return -1;
    size_t done = 0;
    while (done < n) {
        ssize_t put = write(f->fd, (const char *)buf + done, n - done);
        if (put > 0) { done += (size_t)put; continue; }
        if (put == 0) { plat_set_last_error(EIO); return -1; }
        if (errno == EINTR) continue;
        plat_set_last_error(errno);
        return -1;
    }
    return 0;
}

int plat_read_all(const char *path_utf8, char **out, size_t *out_len) {
    if (out == NULL || out_len == NULL || path_utf8 == NULL) return -1;
    *out = NULL;
    *out_len = 0;
    PlatFile *f = NULL;
    if (plat_open_read(path_utf8, &f) != 0) return -1;

    struct stat st;
    if (fstat(f->fd, &st) != 0) {
        plat_set_last_error(errno);
        plat_close(f);
        return -1;
    }

    char *buf = NULL;
    size_t len = 0;

    if (S_ISREG(st.st_mode) && st.st_size >= 0) {
        size_t sz = (size_t)st.st_size;
        buf = (char *)siu_malloc(sz + 1);
        if (buf == NULL) { plat_set_last_error(ENOMEM); plat_close(f); return -1; }
        if (sz > 0 && plat_read_exact(f, buf, sz) != 0) {
            siu_free(buf); plat_close(f); return -1;
        }
        buf[sz] = '\0';
        len = sz;
    } else {
        /* pipe/socket/unknown: read and grow on the fly; never perform CRLF<->LF conversion */
        size_t cap = 4096;
        buf = (char *)siu_malloc(cap);
        if (buf == NULL) { plat_set_last_error(ENOMEM); plat_close(f); return -1; }
        for (;;) {
            if (len + 4096 + 1 > cap) {
                size_t nc = cap * 2;
                while (nc < len + 4096 + 1) nc *= 2;
                char *nb = (char *)siu_realloc(buf, nc);
                if (nb == NULL) { siu_free(buf); plat_set_last_error(ENOMEM); plat_close(f); return -1; }
                buf = nb; cap = nc;
            }
            ssize_t n = read(f->fd, buf + len, 4096);
            if (n > 0) { len += (size_t)n; continue; }
            if (n == 0) break;
            if (errno == EINTR) continue;
            plat_set_last_error(errno);
            siu_free(buf); plat_close(f);
            return -1;
        }
        buf[len] = '\0';
    }

    plat_close(f);
    *out = buf;
    *out_len = len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Metadata                                                            */
/* ------------------------------------------------------------------ */

int plat_stat_size(const char *path_utf8, int64_t *out_size) {
    if (path_utf8 == NULL || out_size == NULL) return -1;
    struct stat st;
    if (stat(path_utf8, &st) != 0) { plat_set_last_error(errno); return -1; }
    *out_size = (int64_t)st.st_size;
    return 0;
}

int plat_is_dir(const char *path_utf8, bool *out) {
    if (path_utf8 == NULL || out == NULL) return -1;
    *out = false;
    struct stat st;
    if (stat(path_utf8, &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) return 0; /* does not exist: *out=false, no error */
        plat_set_last_error(errno);
        return -1;
    }
    *out = S_ISDIR(st.st_mode);
    return 0;
}

char plat_path_sep(void) {
    return '/';
}

int plat_norm_path(const char *path_utf8, char *buf, size_t cap) {
    if (path_utf8 == NULL || buf == NULL || cap == 0) return -1;
    char tmp[4096];
    size_t j = 0;
    size_t i = 0;
    bool is_abs = (path_utf8[0] == '/');
    if (is_abs) tmp[j++] = '/';

    while (path_utf8[i] != '\0') {
        if (path_utf8[i] == '/') { i++; continue; }
        size_t start = i;
        while (path_utf8[i] != '\0' && path_utf8[i] != '/') i++;
        size_t len = i - start;

        if (len == 1 && path_utf8[start] == '.') continue;

        if (len == 2 && path_utf8[start] == '.' && path_utf8[start+1] == '.') {
            /* Back up one component; do not back up at the root */
            if (j > 0) {
                if (j == 1 && tmp[0] == '/') {
                    /* already at root, do not back up */
                } else {
                    size_t k = j;
                    while (k > 0 && tmp[k-1] != '/') k--;
                    /* k points to the '/' before the component; back up to before that '/' (keep the root '/') */
                    if (k == 1 && tmp[0] == '/') {
                        j = 1;   /* "/a" -> "/" */
                    } else {
                        j = k;   /* also drop the leading '/' */
                    }
                }
            }
            continue;
        }

        /* Regular component */
        if (j > 0 && tmp[j-1] != '/') tmp[j++] = '/';
        if (j + len >= sizeof tmp) { tmp[0] = '\0'; return -1; }
        memcpy(tmp + j, path_utf8 + start, len);
        j += len;
    }

    /* Strip trailing separator (root excluded) */
    if (j > 1 && tmp[j-1] == '/') j--;
    tmp[j] = '\0';

    int out = snprintf(buf, cap, "%s", tmp);
    return out;
}

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

int plat_now_utc_iso(char *buf, size_t cap) {
    if (buf == NULL || cap < 21) return -1;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        plat_set_last_error(errno);
        return -1;
    }
    struct tm tmv;
    if (gmtime_r(&ts.tv_sec, &tmv) == NULL) {
        plat_set_last_error(EOVERFLOW);
        return -1;
    }
    int r = snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                     tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    if (r < 0 || (size_t)r >= cap) return -1;
    return 0;
}

int64_t plat_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

/* ------------------------------------------------------------------ */
/* Process                                                             */
/* ------------------------------------------------------------------ */

int64_t plat_pid(void) {
    return (int64_t)getpid();
}

const char *plat_platform_name(void) {
    return "linux";
}

const char *plat_arch_name(void) {
#if defined(__x86_64__) || defined(__x86_64) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#else
    struct utsname u;
    if (uname(&u) == 0) {
        if (strstr(u.machine, "x86_64") || strstr(u.machine, "amd64")) return "x86_64";
        if (strstr(u.machine, "aarch64") || strstr(u.machine, "arm64")) return "arm64";
        if (strstr(u.machine, "i386") || strstr(u.machine, "i686")) return "x86";
    }
    return "unknown";
#endif
}

/* ------------------------------------------------------------------ */
/* run_capture                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} PipeBuf;

static void pb_append(PipeBuf *pb, const char *src, size_t n) {
    if (pb->len + n + 1 > pb->cap) {
        size_t nc = pb->cap ? pb->cap * 2 : 8192;
        while (nc < pb->len + n + 1) nc *= 2;
        char *nd = (char *)siu_realloc(pb->data, nc);
        if (nd == NULL) return; /* OOM: drop this append; behavior approximates the read thread on the Windows side */
        pb->data = nd;
        pb->cap = nc;
    }
    memcpy(pb->data + pb->len, src, n);
    pb->len += n;
    pb->data[pb->len] = '\0';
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
        plat_set_last_error(ENOMEM);
        return -1; /* OOM -> E9000 */
    }

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        int e = errno;
        if (out_pipe[0] >= 0) close(out_pipe[0]);
        if (out_pipe[1] >= 0) close(out_pipe[1]);
        if (err_pipe[0] >= 0) close(err_pipe[0]);
        if (err_pipe[1] >= 0) close(err_pipe[1]);
        char eb[160];
        snprintf(eb, sizeof eb, "pipe: %s", strerror(e));
        *out_error = siu_strdup(eb);
        return 0;
    }

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        char eb[160];
        snprintf(eb, sizeof eb, "fork: %s", strerror(e));
        *out_error = siu_strdup(eb);
        return 0;
    }

    if (pid == 0) {
        /* ---- Child process: no malloc/locking allowed; only async-signal-safe calls ---- */
        close(out_pipe[0]);
        close(err_pipe[0]);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[1]);
        close(err_pipe[1]);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        /* exec failed */
        const char *msg = "exec /bin/sh failed\n";
        ssize_t nw = write(STDERR_FILENO, msg, strlen(msg));
        (void)nw;
        _exit(127);
    }

    /* ---- Parent process ---- */
    close(out_pipe[1]);
    close(err_pipe[1]);

    PipeBuf ro = {NULL, 0, 0};
    PipeBuf re = {NULL, 0, 0};
    int out_open = 1, err_open = 1;

    while (out_open || err_open) {
        struct pollfd pfd[2];
        pfd[0].fd = out_pipe[0]; pfd[0].events = POLLIN; pfd[0].revents = 0;
        pfd[1].fd = err_pipe[0]; pfd[1].events = POLLIN; pfd[1].revents = 0;
        int r = poll(pfd, 2, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            int *openp = (i == 0) ? &out_open : &err_open;
            if (!*openp) continue;
            int fd = (i == 0) ? out_pipe[0] : err_pipe[0];
            PipeBuf *pb = (i == 0) ? &ro : &re;
            short rev = pfd[i].revents;
            if (rev & (POLLIN | POLLPRI)) {
                char tmp[4096];
                ssize_t n = read(fd, tmp, sizeof tmp);
                if (n > 0) { pb_append(pb, tmp, (size_t)n); }
                else if (n == 0) { *openp = 0; }
                else if (errno != EINTR) { *openp = 0; }
            } else if (rev & (POLLHUP | POLLERR | POLLNVAL)) {
                /* Drain any leftover bytes before closing */
                char tmp[4096];
                ssize_t n = read(fd, tmp, sizeof tmp);
                if (n > 0) pb_append(pb, tmp, (size_t)n);
                *openp = 0;
            }
        }
    }

    close(out_pipe[0]);
    close(err_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) continue;
        break;
    }
    if (WIFEXITED(status)) *out_code = (int64_t)WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) *out_code = (int64_t)(128 + WTERMSIG(status));
    else *out_code = -1;

    siu_free(*out_stdout);
    siu_free(*out_stderr);
    *out_stdout = ro.data ? ro.data : siu_strdup("");
    *out_stderr = re.data ? re.data : siu_strdup("");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Environment variables                                              */
/* ------------------------------------------------------------------ */

int plat_env_get(const char *name, char **out) {
    if (name == NULL || out == NULL) return -1;
    *out = NULL;
    const char *v = getenv(name);
    if (v == NULL) return 0;
    *out = siu_strdup(v);
    if (*out == NULL) { plat_set_last_error(ENOMEM); return -1; }
    return 0;
}

int plat_env_set(const char *name, const char *value) {
    if (name == NULL || value == NULL) return -1;
    if (name[0] == '\0' || strchr(name, '=') != NULL) {
        plat_set_last_error(EINVAL);
        return -1; /* caller maps this to E0515 */
    }
    if (setenv(name, value, 1) != 0) {
        plat_set_last_error(errno);
        return -1;
    }
    return 0;
}

bool plat_env_has(const char *name) {
    if (name == NULL) return false;
    return getenv(name) != NULL;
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
    if (plat_argv_store != NULL) {
        for (int i = 0; i < plat_argc_store; i++) siu_free(plat_argv_store[i]);
        siu_free(plat_argv_store);
        plat_argv_store = NULL;
    }
    plat_argc_store = 0;
    if (argc <= 0 || argv == NULL) return 0;

    plat_argv_store = (char **)siu_malloc(sizeof(char *) * (size_t)argc);
    if (plat_argv_store == NULL) { plat_set_last_error(ENOMEM); return -1; }
    for (int i = 0; i < argc; i++) {
        plat_argv_store[i] = siu_strdup(argv[i] ? argv[i] : "");
        if (plat_argv_store[i] == NULL) { plat_set_last_error(ENOMEM); return -1; }
    }
    plat_argc_store = argc;
    return 0;
}

int plat_argc(void) { return plat_argc_store; }

const char *plat_argv(int i) {
    if (i < 0 || i >= plat_argc_store) return "";
    return plat_argv_store[i] ? plat_argv_store[i] : "";
}

#endif /* !defined(_WIN32) */