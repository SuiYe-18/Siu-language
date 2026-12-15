/* POSIX implementation of time.*, kept beside mod_time.c so the Windows
 * translation unit stays untouched. Build-linux.sh selects this file. */
#include "stdlib.h"
#include "errors.h"

#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t now_ns_utc(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static Status fn_now_ms(NativeCall *c) {
    uint64_t ns = now_ns_utc();
    nat_return(c, v_int((int64_t)(ns / 1000000ULL)));
    return SIU_OK;
}

static Status fn_now_us(NativeCall *c) {
    uint64_t ns = now_ns_utc();
    nat_return(c, v_int((int64_t)(ns / 1000ULL)));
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
    struct timespec req;
    req.tv_sec = (time_t)(n / 1000);
    req.tv_nsec = (long)((n % 1000) * 1000000LL);
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {
        /* interrupted by a signal: finish the remaining sleep */
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_iso(NativeCall *c) {
    if (nat_check_arity(c, 0, 1) != SIU_OK) return SIU_ERR;
    uint64_t ms;
    if (c->argc == 0) {
        ms = now_ns_utc() / 1000000ULL;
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
    time_t sec = (time_t)(ms / 1000ULL);
    struct tm tm;
    if (gmtime_r(&sec, &tm) == NULL) {
        return nat_raise(c, SIU_E9000, "gmtime_r failed");
    }
    char buf[32];
    int r = snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (r <= 0 || (size_t)r >= sizeof buf) {
        return nat_raise(c, SIU_E9000, "time.iso formatting failed");
    }
    nat_return(c, v_str(buf));
    return SIU_OK;
}

static Status fn_monotonic(NativeCall *c) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return nat_raise(c, SIU_E9000, "clock_gettime(CLOCK_MONOTONIC) failed: %s", strerror(errno));
    }
    int64_t ms = (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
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
