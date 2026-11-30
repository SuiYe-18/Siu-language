/* mod_rand.c — docs/04 §12，5 个函数（doc_row 110..114）
 *   110 rand.int(lo, hi)    -> int    半开 [lo, hi)；lo>=hi → E0515
 *   111 rand.float()        -> float  [0, 1)
 *   112 rand.choice(list)   -> value  空列表 → E0515
 *   113 rand.shuffle(list)  -> list   新列表（Fisher-Yates），不改入参
 *   114 rand.seed(n)        -> nil    确定性种子
 * PRNG：splitmix64（真实算法），进程首次使用时用 GetSystemTimeAsFileTime+GetCurrentProcessId 播种。
 */
#include "stdlib.h"
#include "errors.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdint.h>
#include <math.h>

static uint64_t g_rand_state = 0;
static bool     g_rand_seeded = false;

static void rand_seed_default(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    uint64_t seed = u.QuadPart;
    seed ^= (uint64_t)GetCurrentProcessId() * 0x9E3779B97F4A7C15ULL;
    seed ^= (uint64_t)(uintptr_t)&seed;   /* 地址熵 */
    g_rand_state = seed;
    g_rand_seeded = true;
    /* 多迭代几次把初始状态打散 */
    for (int i = 0; i < 8; i++) {
        g_rand_state += 0x9E3779B97F4A7C15ULL;
        uint64_t z = g_rand_state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z = z ^ (z >> 31);
        (void)z;
    }
}

static uint64_t splitmix64_next(void) {
    if (!g_rand_seeded) rand_seed_default();
    g_rand_state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = g_rand_state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* 返回 [0, 2^64) 的均匀整数 */
static uint64_t rand_u64(void) {
    return splitmix64_next();
}

/* 返回 [0, 1) double */
static double rand_double(void) {
    uint64_t x = splitmix64_next();
    /* 取高 53 位映射到 [0,1) */
    return (double)(x >> 11) * (1.0 / 9007199254740992.0);
}

static Status fn_rand_int(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    int64_t lo = 0, hi = 0;
    if (nat_get_int(c, 0, &lo) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &hi) != SIU_OK) return SIU_ERR;
    if (lo >= hi) {
        return nat_raise(c, SIU_E0515,
                         "rand.int 需要 lo < hi，实际 lo=%lld, hi=%lld",
                         (long long)lo, (long long)hi);
    }
    uint64_t range = (uint64_t)(hi - lo);
    /* 拒绝采样消除模偏差 */
    uint64_t limit = UINT64_MAX - (UINT64_MAX % range);
    uint64_t r;
    do {
        r = rand_u64();
    } while (r >= limit);
    uint64_t off = r % range;
    nat_return(c, v_int(lo + (int64_t)off));
    return SIU_OK;
}

static Status fn_rand_float(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(rand_double()));
    return SIU_OK;
}

static Status fn_rand_choice(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l = NULL;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (l->len == 0) {
        return nat_raise(c, SIU_E0515, "rand.choice 不能作用于空列表");
    }
    uint64_t idx = rand_u64() % l->len;
    Value v = l->items[idx];
    value_retain(v);   /* 调用方持有一份 */
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_rand_shuffle(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l = NULL;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    List *out = list_new_cap(l->len);
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < l->len; i++) {
        Value v = l->items[i];
        value_retain(v);
        if (!list_push(out, v)) {
            list_release(out);
            return nat_raise(c, SIU_E9000, "列表扩容失败");
        }
    }
    /* Fisher-Yates 从后往前 */
    for (size_t i = out->len; i > 1; i--) {
        size_t j = (size_t)(rand_u64() % i);
        Value t = out->items[i - 1];
        out->items[i - 1] = out->items[j];
        out->items[j] = t;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_rand_seed(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t n = 0;
    if (nat_get_int(c, 0, &n) != SIU_OK) return SIU_ERR;
    g_rand_state = (uint64_t)n;
    g_rand_seeded = true;
    nat_return_nil(c);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "rand", "int",     fn_rand_int,     2, 2, false,
      "int(lo, hi) -> int",     "int",    "raise:SIU-E0515", false, 110 },
    { "rand", "float",   fn_rand_float,   0, 0, false,
      "float() -> float",       "float",  "none",            false, 111 },
    { "rand", "choice",  fn_rand_choice,  1, 1, false,
      "choice(list) -> value",  "value",  "raise:SIU-E0515", false, 112 },
    { "rand", "shuffle", fn_rand_shuffle, 1, 1, false,
      "shuffle(list) -> list",  "list",   "raise:SIU-E0515", false, 113 },
    { "rand", "seed",    fn_rand_seed,    1, 1, false,
      "seed(n) -> nil",         "nil",    "raise:SIU-E0515", false, 114 },
};

size_t mod_rand_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
