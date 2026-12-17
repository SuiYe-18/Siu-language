/* mod_net_posix.c - the net module on Linux/BSD (docs/04 rows 164..189)
 *
 * Same surface as the Windows build:
 *   164 net.get(url) -> str                       GET, body as UTF-8 text; HTTP >= 400 raises E1002
 *   165 net.post(url, body) -> str                POST application/x-www-form-urlencoded
 *   166 net.post_json(url, json) -> str           POST application/json
 *   167 net.request(method, url[, body[, headers]]) -> str
 *   168 net.download(url, path) -> int            stream the body to a file, return bytes written
 *   169 net.url_encode(s) -> str                  percent-encode everything outside A-Za-z0-9-_.~
 *   170 net.tcp_connect(host, port) -> int
 *   171 net.tcp_listen(port[, host]) -> int
 *   172 net.tcp_accept(handle) -> int
 *   173 net.tcp_send(handle, data) -> int
 *   174 net.tcp_recv(handle, max[, timeout_ms]) -> str
 *   175 net.tcp_close(handle) -> nil
 *   176 net.udp_bind(port[, host]) -> int
 *   177 net.udp_sendto(handle, host, port, data) -> int
 *   178 net.udp_recvfrom(handle, max[, timeout_ms]) -> list [data, ip, port]
 *   179 net.udp_close(handle) -> nil
 *   180 net.tcp_ping(host, port, timeout_ms) -> bool
 *   181 net.status() -> int
 *   182 net.headers() -> str
 *   183 net.set_timeout(ms) -> nil
 *   184 net.set_proxy("host:port" | "") -> nil
 *   185 net.set_insecure(flag) -> nil
 *   186 net.ws_connect(url[, headers]) -> int       ws:// only on Linux
 *   187 net.ws_send(handle, text) -> int
 *   188 net.ws_recv(handle, max[, timeout_ms]) -> str
 *   189 net.ws_close(handle) -> nil
 *
 * HTTP(S) is delegated to curl(1): it ships with a TLS stack, honours proxies
 * and decodes gzip, so https works without linking OpenSSL into the compiler.
 * TCP/UDP are plain BSD sockets behind the same small handle table the Windows
 * build uses, so a Siu int handle moves between platforms unchanged.
 * WebSocket is implemented for ws:// (no TLS): wss:// needs a TLS stack, which
 * is why it raises E1002 with an explicit message instead of failing opaquely.
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NET_UA              "Siu/0.2.1"
#define NET_MAX_HANDLES     32
#define NET_TIMEOUT_MS      30000
#define NET_MAX_RECV        (4 * 1024 * 1024)

#define NET_KIND_TCP 1
#define NET_KIND_UDP 2
#define NET_KIND_WS  3

typedef struct {
    int  fd;
    int  kind;
    bool used;
} NetSlot;

static NetSlot g_slots[NET_MAX_HANDLES];

static int   g_timeout_ms = NET_TIMEOUT_MS;
static char *g_proxy;          /* siu_malloc, NULL = direct */
static bool  g_insecure;
static int   g_last_status;
static char *g_last_headers;   /* siu_malloc, raw CRLF header block */

/* ---------- handle table ---------- */

static void slot_release(NetSlot *sl) {
    if (sl->fd >= 0) close(sl->fd);
    sl->fd = -1;
    sl->used = false;
}

static int slot_alloc(int fd, int kind) {
    for (int i = 0; i < NET_MAX_HANDLES; i++) {
        if (!g_slots[i].used) {
            g_slots[i].used = true;
            g_slots[i].fd = fd;
            g_slots[i].kind = kind;
            return i + 1;              /* 0 stays "no handle" */
        }
    }
    return -1;
}

static const char *kind_name(int k) {
    return k == NET_KIND_TCP ? "tcp" : k == NET_KIND_UDP ? "udp" : "websocket";
}

static NetSlot *slot_get(NativeCall *c, int64_t h, int kind) {
    if (h < 1 || h > NET_MAX_HANDLES || !g_slots[h - 1].used || g_slots[h - 1].kind != kind) {
        nat_raise(c, SIU_E1004, "handle %lld is not an open %s socket",
                  (long long)h, kind_name(kind));
        return NULL;
    }
    return &g_slots[h - 1];
}

/* ---------- small helpers ---------- */

static void sock_text(int e, char *buf, size_t cap) {
    const char *s = strerror(e);
    snprintf(buf, cap, "%s", s ? s : "unknown socket error");
}

static struct timeval ms_to_tv(int64_t ms) {
    struct timeval tv;
    tv.tv_sec = (time_t)(ms / 1000);
    tv.tv_usec = (suseconds_t)((ms % 1000) * 1000);
    return tv;
}

static bool resolve(const char *host, int64_t port, int socktype, int proto,
                    bool passive, struct addrinfo **res, char *why, size_t cap) {
    if (port < 1 || port > 65535) {
        snprintf(why, cap, "the port must be 1..65535");
        return false;
    }
    char ps[16];
    snprintf(ps, sizeof ps, "%lld", (long long)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = socktype;
    hints.ai_protocol = proto;
    if (passive) hints.ai_flags = AI_PASSIVE;
    int rc = getaddrinfo(host, ps, &hints, res);
    if (rc != 0) {
        snprintf(why, cap, "cannot resolve '%s': %s", host, gai_strerror(rc));
        return false;
    }
    return true;
}

/* ---------- url_encode ---------- */

static Status fn_net_url_encode(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    static const char hex[] = "0123456789ABCDEF";
    StrBuf sb;
    sb_init(&sb);
    bool ok = true;
    for (size_t i = 0; i < s->len_bytes; i++) {
        unsigned char ch = (unsigned char)s->data[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            if (!sb_appendc(&sb, (char)ch)) { ok = false; break; }
        } else {
            char enc[3] = { '%', hex[ch >> 4], hex[ch & 15] };
            if (!sb_append_len(&sb, enc, 3)) { ok = false; break; }
        }
    }
    if (!ok) {
        sb_free(&sb);
        return nat_raise(c, SIU_E9000, "out of memory");
    }
    Str *out = str_new(sb_cstr(&sb), sb.len);
    sb_free(&sb);
    if (!out) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(out));
    return SIU_OK;
}

/* ---------- HTTP through curl ---------- */

static bool curl_available(void) {
    static int cached = -1;
    if (cached < 0) {
        cached = (access("/usr/bin/curl", X_OK) == 0 ||
                  access("/usr/local/bin/curl", X_OK) == 0 ||
                  access("/bin/curl", X_OK) == 0) ? 1 : 0;
    }
    return cached == 1;
}

/* Split a raw "Name: value\r\n" block into curl -H arguments. */
static int header_args(const char *raw, char **out, int max) {
    int n = 0;
    const char *p = raw;
    while (*p && n < max) {
        const char *e = p;
        while (*e && !(e[0] == '\r' && e[1] == '\n')) e++;
        size_t len = (size_t)(e - p);
        if (len > 0) {
            char *line = (char *)siu_malloc(len + 1);
            if (!line) break;
            memcpy(line, p, len);
            line[len] = '\0';
            out[n++] = line;
        }
        if (!*e) break;
        p = e + 2;
    }
    return n;
}

static int parse_status(const char *headers) {
    int status = 0;
    const char *p = headers;
    const char *last = NULL;
    while ((p = strstr(p, "\nHTTP/")) != NULL) { last = p + 1; p++; }
    if (!last && strncmp(headers, "HTTP/", 5) == 0) last = headers;
    if (!last) return 0;
    const char *sp = strchr(last, ' ');
    if (sp) status = atoi(sp + 1);
    return status;
}

/* One HTTP request. body/body_len may be NULL; save_path streams the response
 * to a file instead of memory. out receives the body when save_path is NULL. */
static Status http_call(NativeCall *c, const char *method, const char *url,
                        const char *body, size_t body_len, const char *headers,
                        const char *save_path, StrBuf *out, int64_t *saved_bytes) {
    if (!curl_available()) {
        return nat_raise(c, SIU_E1001,
                         "%s %s: the Linux build talks HTTP through curl, which is not installed",
                         method, url);
    }

    char body_tmp[] = "/tmp/siu-net-XXXXXX";
    char head_tmp[] = "/tmp/siu-net-XXXXXX";
    char err_tmp[]  = "/tmp/siu-net-XXXXXX";
    int fd_body = -1, fd_head = mkstemp(head_tmp), fd_err = mkstemp(err_tmp);
    if (fd_head >= 0) close(fd_head);
    if (fd_err >= 0) close(fd_err);

    Status result = SIU_OK;
    char *body_path = NULL;
    if (body && body_len > 0) {
        fd_body = mkstemp(body_tmp);
        if (fd_body < 0) {
            unlink(head_tmp); unlink(err_tmp);
            return nat_raise(c, SIU_E9000, "cannot create a temporary file for the request body");
        }
        size_t off = 0;
        while (off < body_len) {
            ssize_t w = write(fd_body, body + off, body_len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        close(fd_body);
        body_path = body_tmp;
    }

    char timeout_s[16];
    snprintf(timeout_s, sizeof timeout_s, "%d", (g_timeout_ms + 999) / 1000);
    char max_s[16];
    snprintf(max_s, sizeof max_s, "%d", NET_MAX_RECV);

    char *argv[48];
    int an = 0;
    argv[an++] = (char *)"curl";
    argv[an++] = (char *)"-sS";             /* quiet, but print errors */
    argv[an++] = (char *)"--compressed";    /* WinINet decodes gzip for scripts */
    argv[an++] = (char *)"-L";              /* follow redirects like WinINet */
    argv[an++] = (char *)"--max-time"; argv[an++] = timeout_s;
    argv[an++] = (char *)"--connect-timeout"; argv[an++] = timeout_s;
    argv[an++] = (char *)"-D"; argv[an++] = head_tmp;
    argv[an++] = (char *)"-A"; argv[an++] = (char *)NET_UA;
    argv[an++] = (char *)"-X"; argv[an++] = (char *)method;
    if (g_insecure) argv[an++] = (char *)"-k";
    if (g_proxy && *g_proxy) { argv[an++] = (char *)"-x"; argv[an++] = g_proxy; }
    if (save_path) {
        argv[an++] = (char *)"-o"; argv[an++] = (char *)save_path;
    } else {
        argv[an++] = (char *)"-o"; argv[an++] = (char *)"-";
    }
    if (body_path) { argv[an++] = (char *)"--data-binary"; argv[an++] = body_path; }

    char *hdr_store[12];
    int hcount = 0;
    if (headers && *headers) hcount = header_args(headers, hdr_store, 12);
    for (int i = 0; i < hcount && an < 44; i++) {
        argv[an++] = (char *)"-H";
        argv[an++] = hdr_store[i];
    }
    argv[an++] = (char *)"--url"; argv[an++] = (char *)url;
    argv[an] = NULL;

    int pipefd[2] = { -1, -1 };
    if (!save_path && pipe(pipefd) != 0) {
        for (int i = 0; i < hcount; i++) siu_free(hdr_store[i]);
        if (body_path) unlink(body_path);
        unlink(head_tmp); unlink(err_tmp);
        return nat_raise(c, SIU_E1001, "cannot create a pipe");
    }

    pid_t pid = fork();
    if (pid == 0) {
        int err = open(err_tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (err >= 0) { dup2(err, 2); close(err); }
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, 0); close(devnull); }
        if (!save_path) { dup2(pipefd[1], 1); close(pipefd[1]); close(pipefd[0]); }
        else { int devnull2 = open("/dev/null", O_WRONLY); if (devnull2 >= 0) { dup2(devnull2, 1); close(devnull2); } }
        execvp("curl", argv);
        _exit(127);
    }

    size_t total = 0;
    if (!save_path && pipefd[0] >= 0) close(pipefd[1]);
    if (pid > 0 && !save_path) {
        char body_buf[8192];
        ssize_t got;
        while ((got = read(pipefd[0], body_buf, sizeof body_buf)) > 0) {
            if (!sb_append_len(out, body_buf, (size_t)got)) {
                result = nat_raise(c, SIU_E9000, "%s: out of memory while reading the body", method);
                break;
            }
            total += (size_t)got;
        }
    }
    if (pipefd[0] >= 0) close(pipefd[0]);
    int code = -1;
    if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    /* headers of the last response, like the Windows build keeps them */
    char *hraw = NULL;
    {
        FILE *hf = fopen(head_tmp, "rb");
        if (hf) {
            StrBuf hb;
            sb_init(&hb);
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, hf)) > 0) {
                if (!sb_append_len(&hb, buf, n)) break;
            }
            fclose(hf);
            hraw = sb_take(&hb);
        }
    }
    g_last_status = hraw ? parse_status(hraw) : 0;
    siu_free(g_last_headers);
    g_last_headers = hraw;

    if (result == SIU_OK && code != 0) {
        char why[512] = "";
        FILE *ef = fopen(err_tmp, "rb");
        if (ef) {
            size_t n = fread(why, 1, sizeof why - 1, ef);
            why[n] = '\0';
            fclose(ef);
        }
        size_t wl = strlen(why);
        while (wl > 0 && (why[wl - 1] == '\n' || why[wl - 1] == '\r')) why[--wl] = '\0';
        if (wl == 0) snprintf(why, sizeof why, "curl exited with %d", code);
        if (g_last_status >= 400) {
            result = nat_raise(c, SIU_E1002, "HTTP %d for %s %s", g_last_status, method, url);
        } else {
            result = nat_raise(c, SIU_E1002, "%s %s: %s", method, url, why);
        }
        if (save_path && *save_path) unlink(save_path);
    } else if (result == SIU_OK && g_last_status >= 400) {
        result = nat_raise(c, SIU_E1002, "HTTP %d for %s %s", g_last_status, method, url);
        if (save_path && *save_path) unlink(save_path);
    } else if (result == SIU_OK && save_path && saved_bytes) {
        struct stat st;
        *saved_bytes = (stat(save_path, &st) == 0) ? (int64_t)st.st_size : 0;
    }

    for (int i = 0; i < hcount; i++) siu_free(hdr_store[i]);
    if (body_path) unlink(body_path);
    unlink(head_tmp);
    unlink(err_tmp);
    return result;
}

static Status body_result(NativeCall *c, StrBuf *sb) {
    Str *s = str_new(sb_cstr(sb), sb->len);
    sb_free(sb);
    if (!s) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

static Status fn_net_get(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *url;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    Status r = http_call(c, "GET", url->data, NULL, 0, "Accept: */*\r\n", NULL, &sb, NULL);
    if (r != SIU_OK) {
        sb_free(&sb);
        return r;
    }
    return body_result(c, &sb);
}

static Status post_with(NativeCall *c, const char *headers) {
    Str *url, *body;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &body) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    Status r = http_call(c, "POST", url->data, body->data, body->len_bytes, headers, NULL, &sb, NULL);
    if (r != SIU_OK) {
        sb_free(&sb);
        return r;
    }
    return body_result(c, &sb);
}

static Status fn_net_post(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    return post_with(c, "Content-Type: application/x-www-form-urlencoded\r\nAccept: */*\r\n");
}

static Status fn_net_post_json(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    return post_with(c, "Content-Type: application/json\r\nAccept: application/json\r\n");
}

static Status fn_net_request(NativeCall *c) {
    if (nat_check_arity(c, 2, 4) != SIU_OK) return SIU_ERR;
    Str *method, *url, *body = NULL, *headers = NULL;
    if (nat_get_str(c, 0, &method) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &url) != SIU_OK) return SIU_ERR;
    if (c->argc > 2 && nat_get_str(c, 2, &body) != SIU_OK) return SIU_ERR;
    if (c->argc > 3 && nat_get_str(c, 3, &headers) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    Status r = http_call(c, method->data, url->data,
                         body ? body->data : NULL, body ? body->len_bytes : 0,
                         headers ? headers->data : NULL, NULL, &sb, NULL);
    if (r != SIU_OK) {
        sb_free(&sb);
        return r;
    }
    return body_result(c, &sb);
}

static Status fn_net_download(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *url, *path;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &path) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    int64_t bytes = 0;
    Status r = http_call(c, "GET", url->data, NULL, 0, "Accept: */*\r\n", path->data, &sb, &bytes);
    sb_free(&sb);
    if (r != SIU_OK) return r;
    nat_return(c, v_int(bytes));
    return SIU_OK;
}

/* ---------- request settings and last response ---------- */

static Status fn_net_status(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    nat_return(c, v_int((int64_t)g_last_status));
    return SIU_OK;
}

static Status fn_net_headers(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    nat_return(c, v_str(g_last_headers ? g_last_headers : ""));
    return SIU_OK;
}

static Status fn_net_set_timeout(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t ms;
    if (nat_get_int(c, 0, &ms) != SIU_OK) return SIU_ERR;
    if (ms < 100 || ms > 600000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 100..600000");
    }
    g_timeout_ms = (int)ms;
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_net_set_proxy(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    siu_free(g_proxy);
    g_proxy = NULL;
    if (s->len_bytes > 0) {
        g_proxy = (char *)siu_malloc(s->len_bytes + 1);
        if (!g_proxy) return nat_raise(c, SIU_E9000, "out of memory");
        memcpy(g_proxy, s->data, s->len_bytes);
        g_proxy[s->len_bytes] = '\0';
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_net_set_insecure(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    bool v;
    if (nat_get_bool(c, 0, &v) != SIU_OK) return SIU_ERR;
    g_insecure = v;
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- TCP ---------- */

static Status fn_net_tcp_connect(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *host;
    int64_t port;
    if (nat_get_str(c, 0, &host) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &port) != SIU_OK) return SIU_ERR;

    char why[256];
    struct addrinfo *res = NULL;
    if (!resolve(host->data, port, SOCK_STREAM, IPPROTO_TCP, false, &res, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }

    int fd = -1;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) { last = errno; continue; }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        last = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        char t[256];
        sock_text(last, t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot connect to %s:%lld: %s",
                         host->data, (long long)port, t);
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    int h = slot_alloc(fd, NET_KIND_TCP);
    if (h < 0) {
        close(fd);
        return nat_raise(c, SIU_E1001, "too many open sockets (max %d)", NET_MAX_HANDLES);
    }
    nat_return(c, v_int((int64_t)h));
    return SIU_OK;
}

static Status fn_net_tcp_listen(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    int64_t port;
    Str *host = NULL;
    if (nat_get_int(c, 0, &port) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_str(c, 1, &host) != SIU_OK) return SIU_ERR;

    char why[256];
    struct addrinfo *res = NULL;
    const char *bind_host = (host && host->len_bytes > 0) ? host->data : "0.0.0.0";
    if (!resolve(bind_host, port, SOCK_STREAM, IPPROTO_TCP, true, &res, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }

    int fd = -1;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) { last = errno; continue; }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(fd, SOMAXCONN) == 0) break;
        last = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        char t[256];
        sock_text(last, t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot listen on port %lld: %s", (long long)port, t);
    }

    int h = slot_alloc(fd, NET_KIND_TCP);
    if (h < 0) {
        close(fd);
        return nat_raise(c, SIU_E1001, "too many open sockets (max %d)", NET_MAX_HANDLES);
    }
    nat_return(c, v_int((int64_t)h));
    return SIU_OK;
}

static Status fn_net_tcp_accept(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t h;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, NET_KIND_TCP);
    if (!sl) return SIU_ERR;

    int ns = accept(sl->fd, NULL, NULL);
    if (ns < 0) {
        char t[256];
        sock_text(errno, t, sizeof t);
        return nat_raise(c, SIU_E1003, "accept failed: %s", t);
    }
    int nh = slot_alloc(ns, NET_KIND_TCP);
    if (nh < 0) {
        close(ns);
        return nat_raise(c, SIU_E1001, "too many open sockets (max %d)", NET_MAX_HANDLES);
    }
    nat_return(c, v_int((int64_t)nh));
    return SIU_OK;
}

static Status fn_net_tcp_send(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    int64_t h;
    Str *data;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &data) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, NET_KIND_TCP);
    if (!sl) return SIU_ERR;

    size_t off = 0;
    while (off < data->len_bytes) {
        ssize_t sent = send(sl->fd, data->data + off, data->len_bytes - off, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) continue;
            char t[256];
            sock_text(errno, t, sizeof t);
            return nat_raise(c, SIU_E1005, "send failed after %zu bytes: %s", off, t);
        }
        if (sent == 0) break;
        off += (size_t)sent;
    }
    nat_return(c, v_int((int64_t)off));
    return SIU_OK;
}

static Status fn_net_tcp_recv(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    int64_t h, maxb, timeout = 0;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &maxb) != SIU_OK) return SIU_ERR;
    if (maxb <= 0 || maxb > NET_MAX_RECV) {
        return nat_raise(c, SIU_E1005, "max_bytes must be in 1..%d", NET_MAX_RECV);
    }
    if (c->argc > 2 && nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    if (timeout < 0 || timeout > 3600000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 0..3600000");
    }
    NetSlot *sl = slot_get(c, h, NET_KIND_TCP);
    if (!sl) return SIU_ERR;

    struct timeval tv = ms_to_tv(timeout);
    setsockopt(sl->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char *buf = (char *)siu_malloc((size_t)maxb);
    if (!buf) return nat_raise(c, SIU_E9000, "out of memory");
    ssize_t n = recv(sl->fd, buf, (size_t)maxb, 0);
    if (n < 0) {
        int e = errno;
        siu_free(buf);
        if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) {
            nat_return(c, v_str(""));
            return SIU_OK;
        }
        char t[256];
        sock_text(e, t, sizeof t);
        return nat_raise(c, SIU_E1005, "recv failed: %s", t);
    }
    if (n == 0) {
        siu_free(buf);
        nat_return(c, v_str(""));
        return SIU_OK;
    }
    Str *s = str_new(buf, (size_t)n);
    siu_free(buf);
    if (!s) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

static Status close_handle(NativeCall *c, int kind) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t h;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, kind);
    if (!sl) return SIU_ERR;
    slot_release(sl);
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_net_tcp_close(NativeCall *c) { return close_handle(c, NET_KIND_TCP); }

/* ---------- UDP ---------- */

static Status fn_net_udp_bind(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    int64_t port;
    Str *host = NULL;
    if (nat_get_int(c, 0, &port) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_str(c, 1, &host) != SIU_OK) return SIU_ERR;
    if (port < 1 || port > 65535) return nat_raise(c, SIU_E1003, "the port must be 1..65535");

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        char t[256];
        sock_text(errno, t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot create a udp socket: %s", t);
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (host && host->len_bytes > 0) {
        if (inet_pton(AF_INET, host->data, &addr.sin_addr) != 1) {
            close(fd);
            return nat_raise(c, SIU_E1003, "cannot bind udp to '%s': it is not an IPv4 address",
                             host->data);
        }
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        char t[256];
        sock_text(errno, t, sizeof t);
        close(fd);
        return nat_raise(c, SIU_E1003, "cannot bind udp to port %lld: %s", (long long)port, t);
    }
    int h = slot_alloc(fd, NET_KIND_UDP);
    if (h < 0) {
        close(fd);
        return nat_raise(c, SIU_E1001, "too many open sockets (max %d)", NET_MAX_HANDLES);
    }
    nat_return(c, v_int((int64_t)h));
    return SIU_OK;
}

static Status fn_net_udp_sendto(NativeCall *c) {
    if (nat_check_arity(c, 4, 4) != SIU_OK) return SIU_ERR;
    int64_t h, port;
    Str *host, *data;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &host) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 2, &port) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 3, &data) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, NET_KIND_UDP);
    if (!sl) return SIU_ERR;
    if (port < 1 || port > 65535) return nat_raise(c, SIU_E1003, "the port must be 1..65535");

    char why[256];
    struct addrinfo *res = NULL;
    if (!resolve(host->data, port, SOCK_DGRAM, IPPROTO_UDP, false, &res, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }
    ssize_t sent = -1;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        sent = sendto(sl->fd, data->data, data->len_bytes, 0, ai->ai_addr, ai->ai_addrlen);
        if (sent >= 0) break;
        last = errno;
    }
    freeaddrinfo(res);
    if (sent < 0) {
        char t[256];
        sock_text(last, t, sizeof t);
        return nat_raise(c, SIU_E1005, "udp sendto failed: %s", t);
    }
    nat_return(c, v_int((int64_t)sent));
    return SIU_OK;
}

static Status fn_net_udp_recvfrom(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    int64_t h, maxb, timeout = 0;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &maxb) != SIU_OK) return SIU_ERR;
    if (maxb <= 0 || maxb > NET_MAX_RECV) {
        return nat_raise(c, SIU_E1005, "max_bytes must be in 1..%d", NET_MAX_RECV);
    }
    if (c->argc > 2 && nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    if (timeout < 0 || timeout > 3600000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 0..3600000");
    }
    NetSlot *sl = slot_get(c, h, NET_KIND_UDP);
    if (!sl) return SIU_ERR;

    struct timeval tv = ms_to_tv(timeout);
    setsockopt(sl->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char *buf = (char *)siu_malloc((size_t)maxb + 1);
    if (!buf) return nat_raise(c, SIU_E9000, "out of memory");

    struct sockaddr_storage from;
    socklen_t flen = sizeof from;
    ssize_t n = recvfrom(sl->fd, buf, (size_t)maxb, 0, (struct sockaddr *)&from, &flen);

    char ip[64] = "";
    int port = 0;
    if (n >= 0) {
        buf[n] = '\0';
        if (from.ss_family == AF_INET) {
            struct sockaddr_in *a = (struct sockaddr_in *)&from;
            inet_ntop(AF_INET, &a->sin_addr, ip, sizeof ip);
            port = (int)ntohs(a->sin_port);
        } else if (from.ss_family == AF_INET6) {
            struct sockaddr_in6 *a = (struct sockaddr_in6 *)&from;
            inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof ip);
            port = (int)ntohs(a->sin6_port);
        }
    } else {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            char t[256];
            sock_text(errno, t, sizeof t);
            siu_free(buf);
            return nat_raise(c, SIU_E1005, "udp recvfrom failed: %s", t);
        }
        n = 0;
    }

    List *l = list_new();
    if (!l) {
        siu_free(buf);
        return nat_raise(c, SIU_E9000, "out of memory");
    }
    Value vals[3];
    vals[0] = v_str(n > 0 ? buf : "");
    vals[1] = v_str(ip);
    vals[2] = v_int((int64_t)port);
    siu_free(buf);
    bool ok = true;
    for (int i = 0; i < 3; i++) {
        if (vals[i].type == V_NIL || !list_push(l, vals[i])) {
            value_release(vals[i]);
            for (int j = i + 1; j < 3; j++) value_release(vals[j]);
            ok = false;
            break;
        }
    }
    if (!ok) {
        list_release(l);
        return nat_raise(c, SIU_E9000, "out of memory");
    }
    nat_return(c, v_list(l));
    return SIU_OK;
}

static Status fn_net_udp_close(NativeCall *c) { return close_handle(c, NET_KIND_UDP); }

/* ---------- ping ---------- */

static Status fn_net_tcp_ping(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    Str *host;
    int64_t port, timeout;
    if (nat_get_str(c, 0, &host) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &port) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    if (timeout <= 0 || timeout > 60000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 1..60000");
    }

    char why[256];
    struct addrinfo *res = NULL;
    if (!resolve(host->data, port, SOCK_STREAM, IPPROTO_TCP, false, &res, why, sizeof why)) {
        nat_return(c, v_bool(false));
        return SIU_OK;
    }

    bool reachable = false;
    for (struct addrinfo *ai = res; ai && !reachable; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        int fl = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            reachable = true;
        } else if (errno == EINPROGRESS) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = ms_to_tv(timeout);
            if (select(fd + 1, NULL, &wfds, NULL, &tv) > 0) {
                int err = 0;
                socklen_t elen = sizeof err;
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) == 0 && err == 0) {
                    reachable = true;
                }
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    nat_return(c, v_bool(reachable));
    return SIU_OK;
}

/* ---------- WebSocket (ws:// only, no TLS on Linux) ---------- */

static uint32_t rng_state;
static uint32_t rng_next(void) {
    if (rng_state == 0) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        rng_state = (uint32_t)(ts.tv_sec * 1000000000u + (uint32_t)ts.tv_nsec) | 1u;
    }
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static const char b64tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_encode3(const unsigned char *in, char *out4) {
    uint32_t v = ((uint32_t)in[0] << 16) | ((uint32_t)in[1] << 8) | in[2];
    out4[0] = b64tab[(v >> 18) & 63];
    out4[1] = b64tab[(v >> 12) & 63];
    out4[2] = b64tab[(v >> 6) & 63];
    out4[3] = b64tab[v & 63];
}

static Status wss_needs_tls(NativeCall *c) {
    return nat_raise(c, SIU_E1002,
                     "wss:// needs a TLS stack the Linux build does not ship; use ws:// or https: via net.get");
}

static Status fn_net_ws_connect(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    Str *url;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (strncmp(url->data, "wss://", 6) == 0) return wss_needs_tls(c);
    if (strncmp(url->data, "ws://", 5) != 0) {
        return nat_raise(c, SIU_E1002, "ws_connect needs a ws:// url, got '%s'", url->data);
    }
    const char *p = url->data + 5;
    const char *slash = strchr(p, '/');
    size_t hostlen = slash ? (size_t)(slash - p) : strlen(p);
    const char *path = slash ? slash : "/";
    if (hostlen == 0) return nat_raise(c, SIU_E1002, "ws_connect needs a host in '%s'", url->data);

    char hostbuf[256];
    if (hostlen >= sizeof hostbuf) return nat_raise(c, SIU_E1002, "the host name is too long");
    memcpy(hostbuf, p, hostlen);
    hostbuf[hostlen] = '\0';
    long long port = 80;
    char *colon = strrchr(hostbuf, ':');
    if (colon) {
        *colon = '\0';
        port = atoll(colon + 1);
    }

    char why[256];
    struct addrinfo *res = NULL;
    if (!resolve(hostbuf, port, SOCK_STREAM, IPPROTO_TCP, false, &res, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return nat_raise(c, SIU_E1003, "cannot connect to %s:%lld", hostbuf, port);

    unsigned char key[16];
    for (int i = 0; i < 16; i += 4) {
        uint32_t r = rng_next();
        key[i] = (unsigned char)(r >> 24);
        key[i + 1] = (unsigned char)(r >> 16);
        key[i + 2] = (unsigned char)(r >> 8);
        key[i + 3] = (unsigned char)r;
    }
    char keyb64[25];
    {
        size_t o = 0;
        for (int i = 0; i + 2 < 16; i += 3) {
            b64_encode3(key + i, keyb64 + o);
            o += 4;
        }
        /* last byte: 16 % 3 == 1 */
        uint32_t v = (uint32_t)key[15] << 16;
        keyb64[o++] = b64tab[(v >> 18) & 63];
        keyb64[o++] = b64tab[(v >> 12) & 63];
        keyb64[o++] = '=';
        keyb64[o++] = '=';
        keyb64[o] = '\0';
    }

    char req[1024];
    int rn = snprintf(req, sizeof req,
                      "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
                      "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
                      "Sec-WebSocket-Version: 13\r\nUser-Agent: %s\r\n\r\n",
                      path, hostbuf, keyb64, NET_UA);
    if (rn <= 0 || (size_t)rn >= sizeof req) {
        close(fd);
        return nat_raise(c, SIU_E1002, "the handshake request is too long");
    }
    size_t off = 0;
    while (off < (size_t)rn) {
        ssize_t w = send(fd, req + off, (size_t)rn - off, MSG_NOSIGNAL);
        if (w <= 0) { close(fd); return nat_raise(c, SIU_E1003, "cannot send the handshake"); }
        off += (size_t)w;
    }
    /* read the response head only: any bytes after the blank line are the
     * first frame and are kept in the slot's buffer */
    char head[4096];
    size_t hn = 0;
    while (hn < sizeof head - 1) {
        ssize_t r = recv(fd, head + hn, sizeof head - 1 - hn, 0);
        if (r <= 0) { close(fd); return nat_raise(c, SIU_E1003, "the server closed the handshake"); }
        hn += (size_t)r;
        head[hn] = '\0';
        if (strstr(head, "\r\n\r\n")) break;
    }
    if (!strstr(head, "101")) {
        close(fd);
        return nat_raise(c, SIU_E1002, "the server refused the websocket upgrade");
    }
    int h = slot_alloc(fd, NET_KIND_WS);
    if (h < 0) {
        close(fd);
        return nat_raise(c, SIU_E1001, "too many open sockets (max %d)", NET_MAX_HANDLES);
    }
    nat_return(c, v_int((int64_t)h));
    return SIU_OK;
}

static Status fn_net_ws_send(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    int64_t h;
    Str *text;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &text) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, NET_KIND_WS);
    if (!sl) return SIU_ERR;

    size_t n = text->len_bytes;
    size_t hdr = (n < 126) ? 2 : (n < 65536 ? 4 : 10);
    unsigned char *frame = (unsigned char *)siu_malloc(hdr + 4 + n);
    if (!frame) return nat_raise(c, SIU_E9000, "out of memory");
    size_t p = 0;
    frame[p++] = 0x81;                    /* FIN + text */
    if (n < 126) {
        frame[p++] = (unsigned char)(0x80 | n);
    } else if (n < 65536) {
        frame[p++] = 0x80 | 126;
        frame[p++] = (unsigned char)(n >> 8);
        frame[p++] = (unsigned char)(n & 0xFF);
    } else {
        frame[p++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) frame[p++] = (unsigned char)((uint64_t)n >> (8 * i));
    }
    unsigned char mask[4];
    uint32_t r = rng_next();
    mask[0] = (unsigned char)(r >> 24);
    mask[1] = (unsigned char)(r >> 16);
    mask[2] = (unsigned char)(r >> 8);
    mask[3] = (unsigned char)r;
    for (int i = 0; i < 4; i++) frame[p++] = mask[i];
    for (size_t i = 0; i < n; i++) frame[p++] = (unsigned char)text->data[i] ^ mask[i & 3];

    size_t off = 0;
    while (off < p) {
        ssize_t w = send(sl->fd, frame + off, p - off, MSG_NOSIGNAL);
        if (w <= 0) {
            siu_free(frame);
            return nat_raise(c, SIU_E1005, "websocket send failed");
        }
        off += (size_t)w;
    }
    siu_free(frame);
    nat_return(c, v_int((int64_t)p));
    return SIU_OK;
}

static Status fn_net_ws_recv(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    int64_t h, maxb, timeout = 0;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &maxb) != SIU_OK) return SIU_ERR;
    if (maxb <= 0 || maxb > NET_MAX_RECV) {
        return nat_raise(c, SIU_E1005, "max_bytes must be in 1..%d", NET_MAX_RECV);
    }
    if (c->argc > 2 && nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    NetSlot *sl = slot_get(c, h, NET_KIND_WS);
    if (!sl) return SIU_ERR;

    struct timeval tv = ms_to_tv(timeout);
    setsockopt(sl->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    for (;;) {
        unsigned char b0, b1;
        if (recv(sl->fd, &b0, 1, MSG_WAITALL) != 1) { nat_return(c, v_str("")); return SIU_OK; }
        if (recv(sl->fd, &b1, 1, MSG_WAITALL) != 1) { nat_return(c, v_str("")); return SIU_OK; }
        int opcode = b0 & 0x0F;
        int masked = b1 & 0x80;
        uint64_t len = (uint64_t)(b1 & 0x7F);
        if (len == 126) {
            unsigned char e[2];
            if (recv(sl->fd, e, 2, MSG_WAITALL) != 2) { nat_return(c, v_str("")); return SIU_OK; }
            len = ((uint64_t)e[0] << 8) | e[1];
        } else if (len == 127) {
            unsigned char e[8];
            if (recv(sl->fd, e, 8, MSG_WAITALL) != 8) { nat_return(c, v_str("")); return SIU_OK; }
            len = 0;
            for (int i = 0; i < 8; i++) len = (len << 8) | e[i];
        }
        unsigned char mask[4] = { 0, 0, 0, 0 };
        if (masked && recv(sl->fd, mask, 4, MSG_WAITALL) != 4) {
            nat_return(c, v_str(""));
            return SIU_OK;
        }
        if (len > (uint64_t)maxb) len = (uint64_t)maxb;
        char *buf = (char *)siu_malloc((size_t)len + 1);
        if (!buf) return nat_raise(c, SIU_E9000, "out of memory");
        size_t got = 0;
        while (got < len) {
            ssize_t r = recv(sl->fd, buf + got, (size_t)len - got, 0);
            if (r <= 0) break;
            got += (size_t)r;
        }
        buf[got] = '\0';
        if (masked) for (size_t i = 0; i < got; i++) buf[i] = (char)(buf[i] ^ mask[i & 3]);
        if (opcode == 0x8) {                   /* close */
            siu_free(buf);
            nat_return(c, v_str(""));
            return SIU_OK;
        }
        if (opcode == 0x9) {                   /* ping -> pong */
            unsigned char pong[2] = { 0x8A, 0x80 };
            unsigned char m[4] = { 0, 0, 0, 0 };
            send(sl->fd, pong, 2, MSG_NOSIGNAL);
            send(sl->fd, m, 4, MSG_NOSIGNAL);
            siu_free(buf);
            continue;
        }
        if (opcode == 0xA) {                   /* pong */
            siu_free(buf);
            continue;
        }
        Str *s = str_new(buf, got);
        siu_free(buf);
        if (!s) return nat_raise(c, SIU_E9000, "out of memory");
        nat_return(c, v_str_owned(s));
        return SIU_OK;
    }
}

static Status fn_net_ws_close(NativeCall *c) { return close_handle(c, NET_KIND_WS); }

/* ---------- registry ---------- */

static const NativeEntry entries[] = {
    { "net", "get",        fn_net_get,        1, 1, false, "get(url) -> str",                       "str",  "raise:SIU-E1001|SIU-E1002", false, 164 },
    { "net", "post",       fn_net_post,       2, 2, false, "post(url, body) -> str",                "str",  "raise:SIU-E1001|SIU-E1002", false, 165 },
    { "net", "post_json",  fn_net_post_json,  2, 2, false, "post_json(url, json) -> str",           "str",  "raise:SIU-E1001|SIU-E1002", false, 166 },
    { "net", "request",    fn_net_request,    2, 4, false, "request(method, url[, body[, headers]]) -> str", "str", "raise:SIU-E1001|SIU-E1002", false, 167 },
    { "net", "download",   fn_net_download,   2, 2, false, "download(url, path) -> int",            "int",  "raise:SIU-E1001|SIU-E1002|SIU-E0603", false, 168 },
    { "net", "url_encode", fn_net_url_encode, 1, 1, false, "url_encode(s) -> str",                  "str",  "raise:SIU-E9000", false, 169 },
    { "net", "tcp_connect",fn_net_tcp_connect,2, 2, false, "tcp_connect(host, port) -> int",        "int",  "raise:SIU-E1001|SIU-E1003", false, 170 },
    { "net", "tcp_listen", fn_net_tcp_listen, 1, 2, false, "tcp_listen(port[, host]) -> int",       "int",  "raise:SIU-E1001|SIU-E1003", false, 171 },
    { "net", "tcp_accept", fn_net_tcp_accept, 1, 1, false, "tcp_accept(handle) -> int",             "int",  "raise:SIU-E1001|SIU-E1003|SIU-E1004", false, 172 },
    { "net", "tcp_send",   fn_net_tcp_send,   2, 2, false, "tcp_send(handle, data) -> int",         "int",  "raise:SIU-E1004|SIU-E1005", false, 173 },
    { "net", "tcp_recv",   fn_net_tcp_recv,   2, 3, false, "tcp_recv(handle, max[, timeout_ms]) -> str", "str", "raise:SIU-E1004|SIU-E1005", false, 174 },
    { "net", "tcp_close",  fn_net_tcp_close,  1, 1, false, "tcp_close(handle) -> nil",              "nil",  "raise:SIU-E1004", false, 175 },
    { "net", "udp_bind",   fn_net_udp_bind,   1, 2, false, "udp_bind(port[, host]) -> int",         "int",  "raise:SIU-E1001|SIU-E1003", false, 176 },
    { "net", "udp_sendto", fn_net_udp_sendto, 4, 4, false, "udp_sendto(handle, host, port, data) -> int", "int", "raise:SIU-E1003|SIU-E1004|SIU-E1005", false, 177 },
    { "net", "udp_recvfrom", fn_net_udp_recvfrom, 2, 3, false, "udp_recvfrom(handle, max[, timeout_ms]) -> list", "list", "raise:SIU-E1004|SIU-E1005", false, 178 },
    { "net", "udp_close",  fn_net_udp_close,  1, 1, false, "udp_close(handle) -> nil",              "nil",  "raise:SIU-E1004", false, 179 },
    { "net", "tcp_ping",   fn_net_tcp_ping,   3, 3, false, "tcp_ping(host, port, timeout_ms) -> bool", "bool", "raise:SIU-E1005", false, 180 },
    { "net", "status",     fn_net_status,     0, 0, false, "status() -> int",                       "int",  "none", false, 181 },
    { "net", "headers",    fn_net_headers,    0, 0, false, "headers() -> str",                      "str",  "none", false, 182 },
    { "net", "set_timeout",fn_net_set_timeout,1, 1, false, "set_timeout(ms) -> nil",                 "nil",  "raise:SIU-E1005", false, 183 },
    { "net", "set_proxy",  fn_net_set_proxy,  1, 1, false, "set_proxy(proxy) -> nil",               "nil",  "raise:SIU-E9000", false, 184 },
    { "net", "set_insecure",fn_net_set_insecure,1,1,false,"set_insecure(flag) -> nil",               "nil",  "raise:SIU-E0515", false, 185 },
    { "net", "ws_connect", fn_net_ws_connect, 1, 2, false, "ws_connect(url[, headers]) -> int",      "int",  "raise:SIU-E1001|SIU-E1002|SIU-E1003", false, 186 },
    { "net", "ws_send",    fn_net_ws_send,    2, 2, false, "ws_send(handle, text) -> int",           "int",  "raise:SIU-E1004|SIU-E1005", false, 187 },
    { "net", "ws_recv",    fn_net_ws_recv,    2, 3, false, "ws_recv(handle, max[, timeout_ms]) -> str", "str", "raise:SIU-E1004|SIU-E1005", false, 188 },
    { "net", "ws_close",   fn_net_ws_close,   1, 1, false, "ws_close(handle) -> nil",                "nil",  "raise:SIU-E1004", false, 189 },
};

size_t mod_net_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}