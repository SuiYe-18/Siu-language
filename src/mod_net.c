/* Siu net module (docs/04 rows 164..189)
 * 164 net.get(url) -> str                          GET, body as UTF-8 text; HTTP >= 400 raises E1002
 * 165 net.post(url, body) -> str                   POST with application/x-www-form-urlencoded
 * 166 net.post_json(url, json) -> str               POST with application/json
 * 167 net.request(method, url[, body[, headers]]) -> str
 *                                                  headers is a raw "Name: value\r\n" block
 * 168 net.download(url, path) -> int               stream the body to a file, return bytes written
 * 169 net.url_encode(s) -> str                      percent-encode everything outside A-Za-z0-9-_.~
 * 170 net.tcp_connect(host, port) -> int            blocking connect; handle for the functions below
 * 171 net.tcp_listen(port[, host]) -> int           bind+listen, host defaults to 0.0.0.0
 * 172 net.tcp_accept(handle) -> int                 blocking accept, returns a new handle
 * 173 net.tcp_send(handle, data) -> int             bytes sent (sends the whole string)
 * 174 net.tcp_recv(handle, max[, timeout_ms]) -> str
 *                                                  "" on peer close or timeout
 * 175 net.tcp_close(handle) -> nil
 * 176 net.udp_bind(port[, host]) -> int
 * 177 net.udp_sendto(handle, host, port, data) -> int
 * 178 net.udp_recvfrom(handle, max[, timeout_ms]) -> list [data, ip, port]
 *                                                  empty fields on timeout
 * 179 net.udp_close(handle) -> nil
 * 180 net.tcp_ping(host, port, timeout_ms) -> bool   non-blocking connect probe
 * 181 net.status() -> int                          status of the last HTTP call, 0 if none
 * 182 net.headers() -> str                         raw CRLF header block of the last response
 * 183 net.set_timeout(ms) -> nil                    per-call HTTP timeout, default 30000
 * 184 net.set_proxy("host:port" | "") -> nil         explicit proxy, "" restores the system one
 * 185 net.set_insecure(flag) -> nil                  skip https certificate CN/date checks
 * 186 net.ws_connect(url[, headers]) -> int          ws:// or wss://, returns a handle
 * 187 net.ws_send(handle, text) -> int               one text frame, returns bytes sent
 * 188 net.ws_recv(handle, max[, timeout_ms]) -> str  one message, "" on close/timeout
 * 189 net.ws_close(handle) -> nil                    send a close frame and free the handle
 *
 * HTTP goes through WinINet, so https works without shipping a TLS stack; the
 * system proxy settings apply. WebSocket goes through WinHTTP, which reuses the
 * same system TLS for wss:// and handles masking and control frames itself.
 * TCP/UDP are blocking Winsock sockets behind a small handle table (SOCKET is
 * 64-bit on Win64 and must not leak into Siu ints).
 * Every failure raises a SIU-E10xx code; socket handles are plain ints.
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "common.h"
#include "mod_ws.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wininet.h>

#define NET_UA              "Siu/0.2.1"
#define NET_MAX_HANDLES     32
#define NET_TIMEOUT_MS      30000
#define NET_MAX_RECV        (4 * 1024 * 1024)

#define NET_KIND_TCP 1
#define NET_KIND_UDP 2
#define NET_KIND_WS  3

typedef struct {
    SOCKET s;
    int    kind;
    bool   used;
    unsigned char *pend;   /* bytes already read during the handshake */
    size_t pend_len;
    size_t pend_off;
} NetSlot;

static NetSlot g_slots[NET_MAX_HANDLES];
static bool    g_wsa;

/* Request settings and the last HTTP response, so a program can inspect a
 * status code or a header after the call returned only the body. */
static int   g_timeout_ms = NET_TIMEOUT_MS;
static char *g_proxy;          /* siu_malloc, NULL = use the system settings */
static bool  g_insecure;       /* skip certificate CN/date checks */
static int   g_last_status;
static char *g_last_headers;   /* siu_malloc, raw CRLF header block */

static const char *kind_name(int k) {
    return k == NET_KIND_TCP ? "tcp" : k == NET_KIND_UDP ? "udp" : "websocket";
}

static void set_last_response(int status, HINTERNET req) {
    g_last_status = status;
    siu_free(g_last_headers);
    g_last_headers = NULL;
    if (!req) return;
    DWORD need = 0;
    HttpQueryInfoA(req, HTTP_QUERY_RAW_HEADERS_CRLF, NULL, &need, NULL);
    if (need == 0) return;
    char *p = (char *)siu_malloc((size_t)need + 1);
    if (!p) return;
    DWORD got = need;
    if (HttpQueryInfoA(req, HTTP_QUERY_RAW_HEADERS_CRLF, p, &got, NULL)) {
        p[got < need ? got : need - 1] = '\0';
        g_last_headers = p;
    } else {
        siu_free(p);
    }
}

/* ---------- error text ---------- */

static void msg_trim(char *buf) {
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == '.')) {
        buf[--n] = '\0';
    }
}

static void wsa_text(int code, char *buf, size_t cap) {
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, (DWORD)code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             buf, (DWORD)cap, NULL);
    if (n == 0 || n >= cap) {
        snprintf(buf, cap, "winsock error %d", code);
        return;
    }
    msg_trim(buf);
}

static void win_text(DWORD code, char *buf, size_t cap) {
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             buf, (DWORD)cap, NULL);
    if (n == 0 || n >= cap) {
        snprintf(buf, cap, "system error %lu", (unsigned long)code);
        return;
    }
    msg_trim(buf);
}

/* ---------- Winsock bootstrap and handle table ---------- */

static bool net_wsa(NativeCall *c) {
    if (g_wsa) return true;
    WSADATA wd;
    int rc = WSAStartup(MAKEWORD(2, 2), &wd);
    if (rc != 0) {
        nat_raise(c, SIU_E1001, "cannot start Winsock: %d", rc);
        return false;
    }
    g_wsa = true;
    return true;
}

static int slot_alloc(SOCKET s, int kind) {
    for (int i = 0; i < NET_MAX_HANDLES; i++) {
        if (!g_slots[i].used) {
            g_slots[i].used = true;
            g_slots[i].s = s;
            g_slots[i].kind = kind;
            g_slots[i].pend = NULL;
            g_slots[i].pend_len = 0;
            g_slots[i].pend_off = 0;
            return i;
        }
    }
    return -1;
}

static NetSlot *slot_get(NativeCall *c, int64_t h, int kind) {
    if (h < 0 || h >= NET_MAX_HANDLES || !g_slots[h].used) {
        nat_raise(c, SIU_E1004, "no open %s handle %lld", kind_name(kind), (long long)h);
        return NULL;
    }
    if (g_slots[h].kind != kind) {
        nat_raise(c, SIU_E1004, "handle %lld is not a %s handle", (long long)h, kind_name(kind));
        return NULL;
    }
    return &g_slots[h];
}

static void slot_release(NetSlot *sl) {
    closesocket(sl->s);
    siu_free(sl->pend);
    sl->pend = NULL;
    sl->pend_len = 0;
    sl->pend_off = 0;
    sl->s = INVALID_SOCKET;
    sl->kind = 0;
    sl->used = false;
}

/* ---------- HTTP ---------- */

typedef struct {
    bool  https;
    char  host[256];
    int   port;
    char *path; /* owned by siu_malloc */
} NetUrl;

static bool url_split(const char *url, NetUrl *u, char *why, size_t cap) {
    const char *p;
    memset(u, 0, sizeof *u);
    if (strncmp(url, "http://", 7) == 0) {
        p = url + 7;
    } else if (strncmp(url, "https://", 8) == 0) {
        u->https = true;
        p = url + 8;
    } else {
        snprintf(why, cap, "the url must start with http:// or https://");
        return false;
    }

    const char *end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    size_t alen = (size_t)(end - p);
    if (alen == 0) {
        snprintf(why, cap, "the url has no host");
        return false;
    }
    if (alen >= sizeof u->host) {
        snprintf(why, cap, "the host name is longer than %d bytes", (int)(sizeof u->host - 1));
        return false;
    }
    memcpy(u->host, p, alen);
    u->host[alen] = '\0';
    if (u->host[0] == '[') {
        snprintf(why, cap, "IPv6 literals in brackets are not supported yet");
        return false;
    }

    u->port = u->https ? 443 : 80;
    char *colon = strrchr(u->host, ':');
    if (colon) {
        int port = 0;
        bool digits = false;
        for (const char *q = colon + 1; *q; q++) {
            if (*q < '0' || *q > '9') { digits = false; break; }
            digits = true;
            port = port * 10 + (*q - '0');
            if (port > 65535) break;
        }
        if (!digits || port <= 0 || port > 65535) {
            snprintf(why, cap, "the port is not a number in 1..65535");
            return false;
        }
        *colon = '\0';
        u->port = port;
    }
    if (u->host[0] == '\0') {
        snprintf(why, cap, "the url has no host");
        return false;
    }

    const char *raw = *end ? end : "/";
    const char *hash = strchr(raw, '#');
    size_t plen = hash ? (size_t)(hash - raw) : strlen(raw);
    if (plen == 0) {
        raw = "/";
        plen = 1;
    }
    u->path = (char *)siu_malloc(plen + 2);
    if (!u->path) {
        snprintf(why, cap, "out of memory");
        return false;
    }
    if (raw[0] == '?') {
        u->path[0] = '/';
        memcpy(u->path + 1, raw, plen);
        u->path[plen + 1] = '\0';
    } else {
        memcpy(u->path, raw, plen);
        u->path[plen] = '\0';
    }
    return true;
}

/* One request. Body may be NULL. out is filled unless save_path is set. */
static Status http_call(NativeCall *c, const char *method, const char *url,
                        const char *body, size_t body_len, const char *headers,
                        const char *save_path, StrBuf *out, int64_t *saved_bytes) {
    NetUrl u;
    char why[256];
    if (!url_split(url, &u, why, sizeof why)) {
        return nat_raise(c, SIU_E1001, "invalid url '%s': %s", url, why);
    }

    HINTERNET hNet = NULL, hConn = NULL, hReq = NULL;
    FILE *fp = NULL;
    bool failed = false;
    bool read_err = false;
    char fail[640];
    DWORD status = 0;
    size_t saved = 0;
    static char buf[8192];

    fail[0] = '\0';

    if (save_path && *save_path) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, save_path, -1, NULL, 0);
        if (wlen <= 0) {
            siu_free(u.path);
            return nat_raise(c, SIU_E0603, "cannot write '%s': the path is not valid UTF-8", save_path);
        }
        wchar_t *w = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)wlen);
        if (!w) {
            siu_free(u.path);
            return nat_raise(c, SIU_E9000, "out of memory");
        }
        MultiByteToWideChar(CP_UTF8, 0, save_path, -1, w, wlen);
        fp = _wfopen(w, L"wb");
        siu_free(w);
        if (!fp) {
            siu_free(u.path);
            return nat_raise(c, SIU_E0603, "cannot write '%s'", save_path);
        }
    }

    hNet = g_proxy
        ? InternetOpenA(NET_UA, INTERNET_OPEN_TYPE_PROXY, g_proxy, NULL, 0)
        : InternetOpenA(NET_UA, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (!hNet) {
        DWORD e = GetLastError();
        char t[256];
        win_text(e, t, sizeof t);
        snprintf(fail, sizeof fail, "%s %s: cannot open WinINet (%s)", method, url, t);
        failed = true;
        goto done;
    }
    DWORD timeout = (DWORD)g_timeout_ms;
    InternetSetOptionA(hNet, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof timeout);
    InternetSetOptionA(hNet, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof timeout);
    InternetSetOptionA(hNet, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof timeout);
    /* WinINet asks for gzip/deflate by default; decode it instead of handing
     * compressed bytes to scripts that asked for text. */
    BOOL decoding = TRUE;
    InternetSetOptionA(hNet, INTERNET_OPTION_HTTP_DECODING, &decoding, sizeof decoding);

    hConn = InternetConnectA(hNet, u.host, (INTERNET_PORT)u.port, NULL, NULL,
                             INTERNET_SERVICE_HTTP, 0, (DWORD_PTR)0);
    if (!hConn) {
        DWORD e = GetLastError();
        char t[256];
        win_text(e, t, sizeof t);
        snprintf(fail, sizeof fail, "%s %s: cannot connect to %s:%d (%s)",
                 method, url, u.host, u.port, t);
        failed = true;
        goto done;
    }

    DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
                  INTERNET_FLAG_PRAGMA_NOCACHE | INTERNET_FLAG_NO_UI;
    if (u.https) {
        flags |= INTERNET_FLAG_SECURE;
        if (g_insecure) {
            flags |= INTERNET_FLAG_IGNORE_CERT_CN_INVALID |
                     INTERNET_FLAG_IGNORE_CERT_DATE_INVALID;
        }
    }
    hReq = HttpOpenRequestA(hConn, method, u.path, NULL, NULL, NULL, flags, (DWORD_PTR)0);
    if (!hReq) {
        DWORD e = GetLastError();
        char t[256];
        win_text(e, t, sizeof t);
        snprintf(fail, sizeof fail, "%s %s: cannot build the request (%s)", method, url, t);
        failed = true;
        goto done;
    }

    if (headers && *headers) {
        if (!HttpAddRequestHeadersA(hReq, headers, (DWORD)-1,
                                    HTTP_ADDREQ_FLAG_ADD | HTTP_ADDREQ_FLAG_REPLACE)) {
            DWORD e = GetLastError();
            char t[256];
            win_text(e, t, sizeof t);
            snprintf(fail, sizeof fail, "%s %s: cannot add request headers (%s)", method, url, t);
            failed = true;
            goto done;
        }
    }

    if (!HttpSendRequestA(hReq, NULL, 0, body ? (LPVOID)body : NULL, (DWORD)body_len)) {
        DWORD e = GetLastError();
        char t[256];
        win_text(e, t, sizeof t);
        DWORD slen = sizeof status;
        HttpQueryInfoA(hReq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &slen, NULL);
        if (status) {
            snprintf(fail, sizeof fail, "%s %s failed: %s (HTTP %lu)", method, url, t,
                     (unsigned long)status);
        } else {
            snprintf(fail, sizeof fail, "%s %s failed: %s", method, url, t);
        }
        failed = true;
        goto done;
    }

    for (;;) {
        DWORD got = 0;
        if (!InternetReadFile(hReq, buf, (DWORD)sizeof buf, &got)) {
            DWORD e = GetLastError();
            char t[256];
            win_text(e, t, sizeof t);
            snprintf(fail, sizeof fail, "%s %s: reading the body failed (%s)", method, url, t);
            read_err = true;
            break;
        }
        if (got == 0) break;
        if (fp) {
            if (fwrite(buf, 1, (size_t)got, fp) != (size_t)got) {
                snprintf(fail, sizeof fail, "%s: cannot write the downloaded bytes", save_path);
                read_err = true;
                break;
            }
            saved += (size_t)got;
        } else {
            if (!sb_append_len(out, buf, (size_t)got)) {
                snprintf(fail, sizeof fail, "%s: out of memory while reading the body", method);
                failed = true;
                break;
            }
        }
    }
    if (read_err) failed = true;

    {
        DWORD slen = sizeof status;
        if (!HttpQueryInfoA(hReq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &slen, NULL)) {
            status = 0;
        }
        if (status >= 400) {
            snprintf(fail, sizeof fail, "HTTP %lu for %s %s", (unsigned long)status, method, url);
            failed = true;
        }
    }

done:
    if (hReq) {
        DWORD st = 0, slen = sizeof st;
        HttpQueryInfoA(hReq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &st, &slen, NULL);
        set_last_response((int)st, hReq);
    } else {
        g_last_status = 0;
        siu_free(g_last_headers);
        g_last_headers = NULL;
    }
    if (fp) fclose(fp);
    if (hReq) InternetCloseHandle(hReq);
    if (hConn) InternetCloseHandle(hConn);
    if (hNet) InternetCloseHandle(hNet);
    siu_free(u.path);
    if (failed) {
        if (save_path && *save_path) DeleteFileA(save_path);
        return nat_raise(c, SIU_E1002, "%s", fail);
    }
    if (saved_bytes) *saved_bytes = (int64_t)saved;
    return SIU_OK;
}

static Status fn_net_get(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *url;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    Status r = http_call(c, "GET", url->data, NULL, 0,
                         "Accept: */*\r\n", NULL, &sb, NULL);
    if (r != SIU_OK) {
        sb_free(&sb);
        return r;
    }
    Str *s = str_new(sb_cstr(&sb), sb.len);
    sb_free(&sb);
    if (!s) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

static Status http_body_call(NativeCall *c, const char *method, const char *headers,
                             Str *url, const char *body, size_t body_len) {
    StrBuf sb;
    sb_init(&sb);
    Status r = http_call(c, method, url->data, body, body_len, headers, NULL, &sb, NULL);
    if (r != SIU_OK) {
        sb_free(&sb);
        return r;
    }
    Str *s = str_new(sb_cstr(&sb), sb.len);
    sb_free(&sb);
    if (!s) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

static Status fn_net_post(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *url, *body;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &body) != SIU_OK) return SIU_ERR;
    return http_body_call(c, "POST",
                          "Content-Type: application/x-www-form-urlencoded\r\nAccept: */*\r\n",
                          url, body->data, body->len_bytes);
}

static Status fn_net_post_json(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *url, *body;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &body) != SIU_OK) return SIU_ERR;
    return http_body_call(c, "POST",
                          "Content-Type: application/json\r\nAccept: application/json\r\n",
                          url, body->data, body->len_bytes);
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
    Str *s = str_new(sb_cstr(&sb), sb.len);
    sb_free(&sb);
    if (!s) return nat_raise(c, SIU_E9000, "out of memory");
    nat_return(c, v_str_owned(s));
    return SIU_OK;
}

static Status fn_net_download(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *url, *path;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &path) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    int64_t bytes = 0;
    Status r = http_call(c, "GET", url->data, NULL, 0,
                         "Accept: */*\r\n", path->data, &sb, &bytes);
    sb_free(&sb);
    if (r != SIU_OK) return r;
    nat_return(c, v_int(bytes));
    return SIU_OK;
}

/* ---------- url_encode ---------- */

static Status fn_net_url_encode(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    StrBuf sb;
    sb_init(&sb);
    static const char hex[] = "0123456789ABCDEF";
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
    net_ws_conf(g_timeout_ms, g_insecure);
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
    net_ws_conf(g_timeout_ms, g_insecure);
    nat_return_nil(c);
    return SIU_OK;
}

/* ---------- TCP ---------- */

static bool tcp_resolve(const char *host, int64_t port, struct addrinfo **res,
                        bool passive, char *why, size_t cap) {
    if (port < 1 || port > 65535) {
        snprintf(why, cap, "the port must be 1..65535");
        return false;
    }
    char ps[16];
    snprintf(ps, sizeof ps, "%lld", (long long)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (passive) hints.ai_flags = AI_PASSIVE;
    int rc = getaddrinfo(host, ps, &hints, res);
    if (rc != 0) {
        snprintf(why, cap, "cannot resolve '%s': %s", host, gai_strerrorA(rc));
        return false;
    }
    return true;
}

static Status fn_net_tcp_connect(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Str *host;
    int64_t port;
    if (nat_get_str(c, 0, &host) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &port) != SIU_OK) return SIU_ERR;
    if (!net_wsa(c)) return SIU_ERR;

    char why[256];
    struct addrinfo *res = NULL;
    if (!tcp_resolve(host->data, port, &res, false, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }

    SOCKET s = INVALID_SOCKET;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) {
            last = WSAGetLastError();
            continue;
        }
        if (connect(s, ai->ai_addr, (int)ai->ai_addrlen) == 0) break;
        last = WSAGetLastError();
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) {
        char t[256];
        wsa_text(last, t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot connect to %s:%lld: %s",
                         host->data, (long long)port, t);
    }

    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, (int)sizeof nodelay);

    int h = slot_alloc(s, NET_KIND_TCP);
    if (h < 0) {
        closesocket(s);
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
    if (!net_wsa(c)) return SIU_ERR;

    char why[256];
    struct addrinfo *res = NULL;
    if (!tcp_resolve(host ? host->data : "0.0.0.0", port, &res, true, why, sizeof why)) {
        return nat_raise(c, SIU_E1003, "%s", why);
    }

    SOCKET s = INVALID_SOCKET;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) {
            last = WSAGetLastError();
            continue;
        }
        if (bind(s, ai->ai_addr, (int)ai->ai_addrlen) == 0 &&
            listen(s, SOMAXCONN) == 0) {
            break;
        }
        last = WSAGetLastError();
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) {
        char t[256];
        wsa_text(last, t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot listen on port %lld: %s", (long long)port, t);
    }

    int h = slot_alloc(s, NET_KIND_TCP);
    if (h < 0) {
        closesocket(s);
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

    SOCKET ns = accept(sl->s, NULL, NULL);
    if (ns == INVALID_SOCKET) {
        char t[256];
        wsa_text(WSAGetLastError(), t, sizeof t);
        return nat_raise(c, SIU_E1003, "accept failed: %s", t);
    }
    int nh = slot_alloc(ns, NET_KIND_TCP);
    if (nh < 0) {
        closesocket(ns);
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
        int sent = send(sl->s, data->data + off, (int)(data->len_bytes - off), 0);
        if (sent == SOCKET_ERROR) {
            char t[256];
            wsa_text(WSAGetLastError(), t, sizeof t);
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

    DWORD tv = (DWORD)timeout;
    setsockopt(sl->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, (int)sizeof tv);
    char *buf = (char *)siu_malloc((size_t)maxb);
    if (!buf) return nat_raise(c, SIU_E9000, "out of memory");
    int n = recv(sl->s, buf, (int)maxb, 0);
    if (n == SOCKET_ERROR) {
        int e = WSAGetLastError();
        siu_free(buf);
        if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) {
            nat_return(c, v_str(""));
            return SIU_OK;
        }
        char t[256];
        wsa_text(e, t, sizeof t);
        return nat_raise(c, SIU_E1005, "recv failed: %s", t);
    }
    if (n <= 0) {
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
    if (!net_wsa(c)) return SIU_ERR;
    if (port < 1 || port > 65535) return nat_raise(c, SIU_E1003, "the port must be 1..65535");

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        char t[256];
        wsa_text(WSAGetLastError(), t, sizeof t);
        return nat_raise(c, SIU_E1003, "cannot create a udp socket: %s", t);
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (host && *host->data) {
        if (InetPtonA(AF_INET, host->data, &addr.sin_addr) != 1) {
            closesocket(s);
            return nat_raise(c, SIU_E1003, "cannot bind udp to '%s': it is not an IPv4 address", host->data);
        }
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }

    if (bind(s, (struct sockaddr *)&addr, (int)sizeof addr) != 0) {
        char t[256];
        wsa_text(WSAGetLastError(), t, sizeof t);
        closesocket(s);
        return nat_raise(c, SIU_E1003, "cannot bind udp to port %lld: %s", (long long)port, t);
    }
    int h = slot_alloc(s, NET_KIND_UDP);
    if (h < 0) {
        closesocket(s);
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

    char ps[16];
    snprintf(ps, sizeof ps, "%lld", (long long)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    struct addrinfo *res = NULL;
    int rc = getaddrinfo(host->data, ps, &hints, &res);
    if (rc != 0) {
        return nat_raise(c, SIU_E1003, "cannot resolve '%s': %s", host->data, gai_strerrorA(rc));
    }

    int sent = SOCKET_ERROR;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        sent = sendto(sl->s, data->data, (int)data->len_bytes, 0, ai->ai_addr, (int)ai->ai_addrlen);
        if (sent != SOCKET_ERROR) break;
        last = WSAGetLastError();
    }
    freeaddrinfo(res);
    if (sent == SOCKET_ERROR) {
        char t[256];
        wsa_text(last, t, sizeof t);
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

    DWORD tv = (DWORD)timeout;
    setsockopt(sl->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, (int)sizeof tv);
    char *buf = (char *)siu_malloc((size_t)maxb + 1);
    if (!buf) return nat_raise(c, SIU_E9000, "out of memory");

    struct sockaddr_storage from;
    int flen = (int)sizeof from;
    int n = recvfrom(sl->s, buf, (int)maxb, 0, (struct sockaddr *)&from, &flen);

    char ip[64] = "";
    int port = 0;
    if (n >= 0) {
        buf[n] = '\0';
        if (from.ss_family == AF_INET) {
            struct sockaddr_in *a = (struct sockaddr_in *)&from;
            InetNtopA(AF_INET, &a->sin_addr, ip, (DWORD)sizeof ip);
            port = (int)ntohs(a->sin_port);
        } else if (from.ss_family == AF_INET6) {
            struct sockaddr_in6 *a = (struct sockaddr_in6 *)&from;
            InetNtopA(AF_INET6, &a->sin6_addr, ip, (DWORD)sizeof ip);
            port = (int)ntohs(a->sin6_port);
        }
    } else {
        int e = WSAGetLastError();
        if (e != WSAETIMEDOUT && e != WSAEWOULDBLOCK) {
            siu_free(buf);
            char t[256];
            wsa_text(e, t, sizeof t);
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

/* ---------- ping (non-blocking connect probe) ---------- */

static Status fn_net_tcp_ping(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    Str *host;
    int64_t port, timeout;
    if (nat_get_str(c, 0, &host) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &port) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    if (!net_wsa(c)) return SIU_ERR;
    if (timeout <= 0 || timeout > 60000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 1..60000");
    }

    char why[256];
    struct addrinfo *res = NULL;
    if (!tcp_resolve(host->data, port, &res, false, why, sizeof why)) {
        nat_return(c, v_bool(false));
        return SIU_OK;
    }

    bool reachable = false;
    for (struct addrinfo *ai = res; ai && !reachable; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        unsigned long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc == 0) {
            reachable = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            struct timeval tv;
            tv.tv_sec = (long)(timeout / 1000);
            tv.tv_usec = (long)((timeout % 1000) * 1000);
            if (select(0, NULL, &wfds, NULL, &tv) > 0) {
                int err = 0;
                int elen = (int)sizeof err;
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &elen) == 0 && err == 0) {
                    reachable = true;
                }
            }
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    nat_return(c, v_bool(reachable));
    return SIU_OK;
}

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
    { "net", "ws_connect", net_ws_connect, 1, 2, false, "ws_connect(url[, headers]) -> int",      "int",  "raise:SIU-E1001|SIU-E1002|SIU-E1003", false, 186 },
    { "net", "ws_send",    net_ws_send,    2, 2, false, "ws_send(handle, text) -> int",           "int",  "raise:SIU-E1004|SIU-E1005", false, 187 },
    { "net", "ws_recv",    net_ws_recv,    2, 3, false, "ws_recv(handle, max[, timeout_ms]) -> str", "str", "raise:SIU-E1004|SIU-E1005", false, 188 },
    { "net", "ws_close",   net_ws_close,     1, 1, false, "ws_close(handle) -> nil",                "nil",  "raise:SIU-E1004", false, 189 },
};

size_t mod_net_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
