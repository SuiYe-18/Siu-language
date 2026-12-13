/* mod_time.c - docs/04 §11, 5 functions (doc_row 105..109)
 *   105 time.now_ms()      -> int   Unix epoch milliseconds (UTC)
 *   106 time.now_us()      -> int   Unix epoch microseconds (UTC)
 *   107 time.sleep_ms(n)   -> nil   n must be int>=0, otherwise E0515
 *   108 time.iso(ms?)      -> str   UTC ISO-8601 with Z
 *   109 time.monotonic()   -> int   monotonic milliseconds (QueryPerformanceCounter)
 * Failure codes: E0515 (invalid argument type/value).
 */
#include "stdlib.h"
#include "errors.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdint.h>
#include <stdio.h>

/* FILETIME counts 100ns intervals since 1601-01-01 UTC.
 * 1970-01-01 UTC = 11644473600 seconds = 11644473600 * 10^7 100ns intervals. */
#define EPOCH_1601_TO_1970_100NS (116444736000000000ULL)

static uint64_t filetime_to_100ns(const FILETIME *ft) {
    ULARGE_INTEGER u;
    u.LowPart  = ft->dwLowDateTime;
    u.HighPart = ft->dwHighDateTime;
    return u.QuadPart;
}

static uint64_t now_100ns_utc(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return filetime_to_100ns(&ft);
}

static Status fn_now_ms(NativeCall *c) {
    uint64_t t = now_100ns_utc();
    uint64_t ms = (t - EPOCH_1601_TO_1970_100NS) / 10000ULL;
    nat_return(c, v_int((int64_t)ms));
    return SIU_OK;
}

static Status fn_now_us(NativeCall *c) {
    uint64_t t = now_100ns_utc();
    uint64_t us = (t - EPOCH_1601_TO_1970_100NS) / 10ULL;
    nat_return(c, v_int((int64_t)us));
    return SIU_OK;
}

static Status fn_sleep_ms(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t n = 0;
    if (nat_get_int(c, 0, &n) != SIU_OK) return SIU_ERR;
    if (n < 0) {
        return nat_raise(c, SIU_E0515,
                         "time.sleep_ms: argument must not be negative, got %lld",
                         (long long)n);
    }
    Sleep((DWORD)n);
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_iso(NativeCall *c) {
    if (nat_check_arity(c, 0, 1) != SIU_OK) return SIU_ERR;
    uint64_t ms;
    if (c->argc == 0) {
        uint64_t t = now_100ns_utc();
        ms = (t - EPOCH_1601_TO_1970_100NS) / 10000ULL;
    } else {
        int64_t v = 0;
        if (nat_get_int(c, 0, &v) != SIU_OK) return SIU_ERR;
        if (v < 0) {
            return nat_raise(c, SIU_E0515,
                             "time.iso: millisecond argument must not be negative, got %lld",
                             (long long)v);
        }
        ms = (uint64_t)v;
    }
    /* ms -> FILETIME (100ns intervals) */
    uint64_t ft100 = ms * 10000ULL + EPOCH_1601_TO_1970_100NS;
    FILETIME ft;
    ft.dwLowDateTime  = (DWORD)(ft100 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft100 >> 32);
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&ft, &st)) {
        return nat_raise(c, SIU_E9000, "FileTimeToSystemTime failed");
    }
    char buf[32];
    int r = snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                     (int)st.wYear, (int)st.wMonth, (int)st.wDay,
                     (int)st.wHour, (int)st.wMinute, (int)st.wSecond);
    if (r <= 0 || (size_t)r >= sizeof buf) {
        return nat_raise(c, SIU_E9000, "time.iso formatting failed");
    }
    nat_return(c, v_str(buf));
    return SIU_OK;
}

static Status fn_monotonic(NativeCall *c) {
    LARGE_INTEGER cnt, freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0) {
        return nat_raise(c, SIU_E9000, "QueryPerformanceFrequency unavailable");
    }
    if (!QueryPerformanceCounter(&cnt)) {
        return nat_raise(c, SIU_E9000, "QueryPerformanceCounter failed");
    }
    /* milliseconds = cnt * 1000 / freq; could multiplying by 1000 overflow 64 bits? cnt is typically < freq*years,
     * i.e. < 10^7 * 3.15e7 ≈ 3e14; times 1000 = 3e17 < 9.2e18, safe. */
    int64_t ms = (int64_t)((cnt.QuadPart * 1000LL) / freq.QuadPart);
    nat_return(c, v_int(ms));
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "time", "now_ms",      fn_now_ms,      0, 0, false,
      "now_ms() -> int",      "int",   "none",           false, 105 },
    { "time", "now_us",      fn_now_us,      0, 0, false,
      "now_us() -> int",      "int",   "none",           false, 106 },
    { "time", "sleep_ms",    fn_sleep_ms,    1, 1, false,
      "sleep_ms(n) -> nil",   "nil",   "raise:SIU-E0515",false, 107 },
    { "time", "iso",         fn_iso,         0, 1, false,
      "iso(ms?) -> str",      "str",   "raise:SIU-E0515",false, 108 },
    { "time", "monotonic",   fn_monotonic,   0, 0, false,
      "monotonic() -> int",   "int",   "none",           false, 109 },
};

size_t mod_time_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
