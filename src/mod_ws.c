/* WebSocket client on WinHTTP: ws:// and wss://, system TLS, automatic masking.
 * Kept out of mod_net.c because MinGW's winhttp.h and wininet.h refuse to be
 * included in the same translation unit. */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "common.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <malloc.h>

#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>

#define WS_MAX       16
#define WS_MAX_RECV  (4 * 1024 * 1024)

typedef struct {
    HINTERNET ws;
    HINTERNET session;
    HINTERNET conn;
    bool used;
} WsSlot;

static WsSlot g_ws[WS_MAX];
static int    g_ws_timeout = 30000;
static bool   g_ws_insecure;

void net_ws_conf(int timeout_ms, bool insecure) {
    g_ws_timeout = timeout_ms;
    g_ws_insecure = insecure;
}

static void ws_slot_close(WsSlot *w) {
    if (w->ws) {
        WinHttpWebSocketClose(w->ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
        WinHttpCloseHandle(w->ws);
    }
    if (w->conn) WinHttpCloseHandle(w->conn);
    if (w->session) WinHttpCloseHandle(w->session);
    memset(w, 0, sizeof *w);
}

static WsSlot *ws_slot_get(NativeCall *c, int64_t h) {
    if (h < 0 || h >= WS_MAX || !g_ws[h].used) {
        nat_raise(c, SIU_E1004, "no open websocket handle %lld", (long long)h);
        return NULL;
    }
    return &g_ws[h];
}

static wchar_t *wide_dup(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)n);
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        siu_free(w);
        return NULL;
    }
    return w;
}

static void winhttp_text(DWORD code, char *buf, size_t cap) {
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             buf, (DWORD)cap, NULL);
    if (n == 0 || n >= cap) {
        snprintf(buf, cap, "WinHTTP error %lu", (unsigned long)code);
        return;
    }
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n' || buf[len - 1] == '.' || buf[len - 1] == ' ')) {
        buf[--len] = '\0';
    }
}

typedef struct {
    bool https;
    char host[256];
    int  port;
    char *path;
} WsUrl;

static bool ws_split(const char *url, WsUrl *u, char *why, size_t cap) {
    memset(u, 0, sizeof *u);
    const char *p;
    if (strncmp(url, "ws://", 5) == 0) {
        p = url + 5;
    } else if (strncmp(url, "wss://", 6) == 0) {
        u->https = true;
        p = url + 6;
    } else {
        snprintf(why, cap, "the url must start with ws:// or wss://");
        return false;
    }

    const char *end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    size_t alen = (size_t)(end - p);
    if (alen == 0 || alen >= sizeof u->host) {
        snprintf(why, cap, "the url has no usable host");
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

Status net_ws_connect(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    Str *url, *headers = NULL;
    if (nat_get_str(c, 0, &url) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_str(c, 1, &headers) != SIU_OK) return SIU_ERR;

    WsUrl u;
    char why[256];
    if (!ws_split(url->data, &u, why, sizeof why)) {
        return nat_raise(c, SIU_E1001, "invalid websocket url '%s': %s", url->data, why);
    }

    HINTERNET session = NULL, conn = NULL, req = NULL, ws = NULL;
    wchar_t *whost = NULL, *wpath = NULL, *whdr = NULL;
    Status st = SIU_OK;
    char fail[1024];
    fail[0] = '\0';

    whost = wide_dup(u.host);
    wpath = wide_dup(u.path);
    if (!whost || !wpath) {
        st = nat_raise(c, SIU_E9000, "out of memory");
        goto done;
    }

    session = WinHttpOpen(L"Siu/0.2.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        char t[256];
        winhttp_text(GetLastError(), t, sizeof t);
        snprintf(fail, sizeof fail, "cannot open WinHTTP (%s)", t);
        st = nat_raise(c, SIU_E1003, "websocket %s: %s", url->data, fail);
        goto done;
    }
    WinHttpSetTimeouts(session, g_ws_timeout, g_ws_timeout, g_ws_timeout, g_ws_timeout);

    conn = WinHttpConnect(session, whost, (INTERNET_PORT)u.port, 0);
    if (!conn) {
        char t[256];
        winhttp_text(GetLastError(), t, sizeof t);
        snprintf(fail, sizeof fail, "cannot connect to %s:%d (%s)", u.host, u.port, t);
        st = nat_raise(c, SIU_E1003, "websocket %s: %s", url->data, fail);
        goto done;
    }

    DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    req = WinHttpOpenRequest(conn, L"GET", wpath, NULL, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!req) {
        char t[256];
        winhttp_text(GetLastError(), t, sizeof t);
        snprintf(fail, sizeof fail, "cannot build the upgrade request (%s)", t);
        st = nat_raise(c, SIU_E1002, "websocket %s: %s", url->data, fail);
        goto done;
    }
    WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    if (u.https && g_ws_insecure) {
        DWORD sec = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                    SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                    SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                    SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &sec, sizeof sec);
    }

    if (headers && headers->len_bytes > 0) {
        size_t hl = headers->len_bytes;
        bool has_end = hl >= 2 && headers->data[hl - 2] == '\r' && headers->data[hl - 1] == '\n';
        char *hb = (char *)siu_malloc(hl + (has_end ? 1 : 3));
        if (!hb) {
            st = nat_raise(c, SIU_E9000, "out of memory");
            goto done;
        }
        memcpy(hb, headers->data, hl);
        if (!has_end) {
            hb[hl++] = '\r';
            hb[hl++] = '\n';
        }
        hb[hl] = '\0';
        whdr = wide_dup(hb);
        siu_free(hb);
        if (!whdr) {
            st = nat_raise(c, SIU_E9000, "out of memory");
            goto done;
        }
        if (!WinHttpAddRequestHeaders(req, whdr, (DWORD)-1,
                                      WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            char t[256];
            winhttp_text(GetLastError(), t, sizeof t);
            snprintf(fail, sizeof fail, "cannot add request headers (%s)", t);
            st = nat_raise(c, SIU_E1002, "websocket %s: %s", url->data, fail);
            goto done;
        }
    }

    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, NULL)) {
        char t[256];
        winhttp_text(GetLastError(), t, sizeof t);
        DWORD status = 0, slen = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
        if (status) {
            snprintf(fail, sizeof fail, "handshake failed: %s (HTTP %lu)", t, (unsigned long)status);
        } else {
            snprintf(fail, sizeof fail, "handshake failed: %s", t);
        }
        st = nat_raise(c, SIU_E1002, "websocket %s: %s", url->data, fail);
        goto done;
    }

    ws = WinHttpWebSocketCompleteUpgrade(req, 0);
    if (!ws) {
        char t[256];
        winhttp_text(GetLastError(), t, sizeof t);
        DWORD status = 0, slen = sizeof status;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
        if (status && status != 101) {
            snprintf(fail, sizeof fail, "handshake rejected (HTTP %lu)", (unsigned long)status);
        } else {
            snprintf(fail, sizeof fail, "cannot upgrade to websocket (%s)", t);
        }
        st = nat_raise(c, SIU_E1002, "websocket %s: %s", url->data, fail);
        goto done;
    }
    WinHttpCloseHandle(req);
    req = NULL;

    int h = -1;
    for (int i = 0; i < WS_MAX; i++) {
        if (!g_ws[i].used) { h = i; break; }
    }
    if (h < 0) {
        st = nat_raise(c, SIU_E1001, "too many open websockets (max %d)", WS_MAX);
        goto done;
    }
    g_ws[h].used = true;
    g_ws[h].ws = ws;
    g_ws[h].session = session;
    g_ws[h].conn = conn;
    ws = NULL;
    session = NULL;
    conn = NULL;
    nat_return(c, v_int((int64_t)h));

done:
    if (ws) WinHttpCloseHandle(ws);
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    if (session) WinHttpCloseHandle(session);
    siu_free(whost);
    siu_free(wpath);
    siu_free(whdr);
    siu_free(u.path);
    return st;
}

Status net_ws_send(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    int64_t h;
    Str *text;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &text) != SIU_OK) return SIU_ERR;
    WsSlot *w = ws_slot_get(c, h);
    if (!w) return SIU_ERR;
    if (text->len_bytes > WS_MAX_RECV) {
        return nat_raise(c, SIU_E1005, "websocket payload is too large");
    }
    DWORD rc = WinHttpWebSocketSend(w->ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                    (PVOID)(void *)text->data, (DWORD)text->len_bytes);
    if (rc != ERROR_SUCCESS) {
        char t[256];
        winhttp_text(rc, t, sizeof t);
        return nat_raise(c, SIU_E1005, "websocket send failed: %s", t);
    }
    nat_return(c, v_int((int64_t)text->len_bytes));
    return SIU_OK;
}

Status net_ws_recv(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    int64_t h, maxb, timeout = 0;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &maxb) != SIU_OK) return SIU_ERR;
    if (maxb <= 0 || maxb > WS_MAX_RECV) {
        return nat_raise(c, SIU_E1005, "max_bytes must be in 1..%d", WS_MAX_RECV);
    }
    if (c->argc > 2 && nat_get_int(c, 2, &timeout) != SIU_OK) return SIU_ERR;
    if (timeout < 0 || timeout > 3600000) {
        return nat_raise(c, SIU_E1005, "timeout_ms must be in 0..3600000");
    }
    WsSlot *w = ws_slot_get(c, h);
    if (!w) return SIU_ERR;

    if (timeout > 0) {
        int t = (int)timeout;
        WinHttpSetTimeouts(w->session, t, t, t, t);
    }

    StrBuf sb;
    sb_init(&sb);
    Status ret = SIU_OK;
    for (;;) {
        char buf[8192];
        DWORD got = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        DWORD rc = WinHttpWebSocketReceive(w->ws, buf, (DWORD)sizeof buf, &got, &type);
        if (rc == ERROR_WINHTTP_TIMEOUT) {
            Str *s = str_new(sb_cstr(&sb), sb.len);
            if (!s) { ret = nat_raise(c, SIU_E9000, "out of memory"); break; }
            nat_return(c, v_str_owned(s));
            break;
        }
        if (rc != ERROR_SUCCESS) {
            char t[256];
            winhttp_text(rc, t, sizeof t);
            ret = nat_raise(c, SIU_E1005, "websocket receive failed: %s", t);
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            ws_slot_close(w);
            Str *s = str_new(sb_cstr(&sb), sb.len);
            if (!s) { ret = nat_raise(c, SIU_E9000, "out of memory"); break; }
            nat_return(c, v_str_owned(s));
            break;
        }
        if (sb.len + (size_t)got > (size_t)maxb) {
            ret = nat_raise(c, SIU_E1005, "websocket message exceeds max_bytes (%lld)", (long long)maxb);
            break;
        }
        if (got > 0 && !sb_append_len(&sb, buf, (size_t)got)) {
            ret = nat_raise(c, SIU_E9000, "out of memory");
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            Str *s = str_new(sb_cstr(&sb), sb.len);
            if (!s) { ret = nat_raise(c, SIU_E9000, "out of memory"); break; }
            nat_return(c, v_str_owned(s));
            break;
        }
    }
    sb_free(&sb);
    return ret;
}

Status net_ws_close(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t h;
    if (nat_get_int(c, 0, &h) != SIU_OK) return SIU_ERR;
    WsSlot *w = ws_slot_get(c, h);
    if (!w) return SIU_ERR;
    ws_slot_close(w);
    nat_return_nil(c);
    return SIU_OK;
}
