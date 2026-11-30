/* Siu 公共基础设施：内存包装、字符串复制、字符串驻留池、i64 溢出检查。
 * 约定：任何分配失败一律返回 NULL / false，绝不 abort，由上层转 SIU-E9000。
 */
#include "common.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

/* ---- 内存包装：失败返回 NULL，绝不 abort ---- */

#ifdef SIU_MEM_STATS
/* 仅在 -DSIU_MEM_STATS 构建里统计分配/释放；默认构建这段不参与编译，零开销。
 * 口径：malloc/calloc/realloc(NULL) 计一次 alloc；realloc(p!=NULL) 同时计一次
 * alloc(新块) 与 free(旧块)；free(p!=NULL) 计一次 free。
 *  thus live = allocs - frees；进程退出时 live==0 即无泄漏。
 * 报告经 atexit 在 main 返回后打印到 stderr。 */
static long long g_ms_allocs = 0;
static long long g_ms_frees = 0;
static long long g_ms_live = 0;
static long long g_ms_live_bytes = 0;
static int g_ms_atexit_done = 0;

void siu_mem_report(void) {
    fprintf(stderr, "SIU_MEM_STATS: allocs=%lld frees=%lld live=%lld live_bytes=%lld\n",
            g_ms_allocs, g_ms_frees, g_ms_live, g_ms_live_bytes);
}

static void ms_ensure_atexit(void) {
    if (!g_ms_atexit_done) {
        g_ms_atexit_done = 1;
        atexit(siu_mem_report);
    }
}
#endif

void *siu_malloc(size_t n) {
#ifdef SIU_MEM_STATS
    void *p = malloc(n);
    if (p) { g_ms_allocs++; g_ms_live++; g_ms_live_bytes += (long long)n; ms_ensure_atexit(); }
    return p;
#else
    return malloc(n);
#endif
}

void *siu_calloc(size_t n, size_t size) {
#ifdef SIU_MEM_STATS
    void *p = calloc(n, size);
    if (p) { g_ms_allocs++; g_ms_live++; g_ms_live_bytes += (long long)(n * size); ms_ensure_atexit(); }
    return p;
#else
    return calloc(n, size);
#endif
}

void *siu_realloc(void *p, size_t n) {
#ifdef SIU_MEM_STATS
    if (p == NULL) {
        void *q = malloc(n);
        if (q) { g_ms_allocs++; g_ms_live++; g_ms_live_bytes += (long long)n; ms_ensure_atexit(); }
        return q;
    }
    /* 旧块被新块取代：计一次 alloc(新) 与 free(旧)，live 不变；失败则旧块仍在。 */
    void *q = realloc(p, n);
    if (q) { g_ms_allocs++; g_ms_frees++; g_ms_live_bytes += (long long)n; /* 旧块字节数未知，只记增量近似 */ ms_ensure_atexit(); }
    return q;
#else
    return realloc(p, n);
#endif
}

void siu_free(void *p) {
#ifdef SIU_MEM_STATS
    if (p) { g_ms_frees++; g_ms_live--; }
#endif
    free(p);
}

#ifndef SIU_MEM_STATS
/* 默认构建：空实现，保持符号存在 */
void siu_mem_report(void) {
}
#endif

char *siu_strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s);
    char *r = (char *)siu_malloc(n + 1);
    if (r == NULL) {
        return NULL;
    }
    memcpy(r, s, n + 1);
    return r;
}

char *siu_strndup(const char *s, size_t n) {
    if (s == NULL) {
        return NULL;
    }
    /* 只在 [0,n) 内找 NUL：调用方常把 n 定成 token 长度、s 指向整份源码，
     * 若先 strlen(s) 会扫到源码末尾，在"每个标识符都不同"的大文件上退化成 O(N²)
     * （66000 个唯一标识符实测 2.6s → 修复后 <20ms）。语义不变：最多复制 avail 字节，
     * avail = min(n, 第一个 NUL 之前)。 */
    size_t avail = 0;
    while (avail < n && s[avail] != '\0') {
        avail++;
    }
    char *r = (char *)siu_malloc(avail + 1);
    if (r == NULL) {
        return NULL;
    }
    if (avail > 0) {
        memcpy(r, s, avail);
    }
    r[avail] = '\0';
    return r;
}

/* ---- 字符串驻留池：可扩容开放寻址哈希表（FNV-1a 64 位） ---- */

struct StrPool {
    char **slots;      /* cap 个槽；NULL 表示空，无墓碑（只插入不删除） */
    size_t cap;        /* 2 的幂 */
    size_t count;
};

static uint64_t sp_hash(const char *s, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

StrPool *sp_new(void) {
    StrPool *sp = (StrPool *)siu_malloc(sizeof(StrPool));
    if (sp == NULL) {
        return NULL;
    }
    sp->cap = 8;
    sp->count = 0;
    sp->slots = (char **)siu_calloc(sp->cap, sizeof(char *));
    if (sp->slots == NULL) {
        siu_free(sp);
        return NULL;
    }
    return sp;
}

static bool sp_grow(StrPool *sp) {
    size_t ncap = sp->cap * 2;
    char **nslots = (char **)siu_calloc(ncap, sizeof(char *));
    if (nslots == NULL) {
        return false;
    }
    size_t mask = ncap - 1;
    for (size_t i = 0; i < sp->cap; i++) {
        char *old = sp->slots[i];
        if (old == NULL) {
            continue;
        }
        size_t h = sp_hash(old, strlen(old)) & mask;
        while (nslots[h] != NULL) {
            h = (h + 1) & mask;
        }
        nslots[h] = old;
    }
    siu_free(sp->slots);
    sp->slots = nslots;
    sp->cap = ncap;
    return true;
}

void sp_free(StrPool *sp) {
    if (sp == NULL) {
        return;
    }
    for (size_t i = 0; i < sp->cap; i++) {
        siu_free(sp->slots[i]);
    }
    siu_free(sp->slots);
    siu_free(sp);
}

const char *sp_intern_len(StrPool *sp, const char *s, size_t n) {
    if (sp == NULL || s == NULL) {
        return NULL;
    }
    /* 装载因子 >= 0.75 时扩容 */
    if ((sp->count + 1) * 4 >= sp->cap * 3) {
        if (!sp_grow(sp)) {
            return NULL;
        }
    }
    size_t mask = sp->cap - 1;
    size_t h = sp_hash(s, n) & mask;
    for (;;) {
        char *slot = sp->slots[h];
        if (slot == NULL) {
            break;
        }
        if (strncmp(slot, s, n) == 0 && slot[n] == '\0') {
            return slot;
        }
        h = (h + 1) & mask;
    }
    char *dup = siu_strndup(s, n);
    if (dup == NULL) {
        return NULL;
    }
    sp->slots[h] = dup;
    sp->count++;
    return dup;
}

const char *sp_intern(StrPool *sp, const char *s) {
    if (s == NULL) {
        return NULL;
    }
    return sp_intern_len(sp, s, strlen(s));
}

size_t sp_count(const StrPool *sp) {
    return sp ? sp->count : 0;
}

/* ---- 有符号 64 位溢出检查：溢出返回 true，*out 不被写入 ---- */

bool i64_add_overflow(int64_t a, int64_t b, int64_t *out) {
#if defined(__has_builtin)
#  if __has_builtin(__builtin_add_overflow)
    return __builtin_add_overflow(a, b, out);
#  else
    if (b >= 0 ? a > INT64_MAX - b : a < INT64_MIN - b) {
        return true;
    }
    *out = a + b;
    return false;
#  endif
#else
    if (b >= 0 ? a > INT64_MAX - b : a < INT64_MIN - b) {
        return true;
    }
    *out = a + b;
    return false;
#endif
}

bool i64_sub_overflow(int64_t a, int64_t b, int64_t *out) {
#if defined(__has_builtin)
#  if __has_builtin(__builtin_sub_overflow)
    return __builtin_sub_overflow(a, b, out);
#  else
    if (b >= 0 ? a < INT64_MIN + b : a > INT64_MAX + b) {
        return true;
    }
    *out = a - b;
    return false;
#  endif
#else
    if (b >= 0 ? a < INT64_MIN + b : a > INT64_MAX + b) {
        return true;
    }
    *out = a - b;
    return false;
#endif
}

bool i64_mul_overflow(int64_t a, int64_t b, int64_t *out) {
#if defined(__has_builtin)
#  if __has_builtin(__builtin_mul_overflow)
    return __builtin_mul_overflow(a, b, out);
#  else
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) return true;
        } else {
            if (b < INT64_MIN / a) return true;
        }
    } else {
        if (b > 0) {
            if (a < INT64_MIN / b) return true;
        } else {
            if (a != 0 && b < INT64_MAX / a) return true;
        }
    }
    *out = a * b;
    return false;
#  endif
#else
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) return true;
        } else {
            if (b < INT64_MIN / a) return true;
        }
    } else {
        if (b > 0) {
            if (a < INT64_MIN / b) return true;
        } else {
            if (a != 0 && b < INT64_MAX / a) return true;
        }
    }
    *out = a * b;
    return false;
#endif
}

bool i64_neg_overflow(int64_t a, int64_t *out) {
    if (a == INT64_MIN) {
        return true;
    }
    *out = -a;
    return false;
}
