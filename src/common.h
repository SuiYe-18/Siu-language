/* Siu common infrastructure: memory, strings, string intern pool.
 * Convention: all siu_* allocation functions return NULL on failure; the caller must map NULL to SIU-E9000 (out of memory),
 * never dereference NULL, and never abort.
 */
#ifndef SIU_COMMON_H
#define SIU_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

void *siu_malloc(size_t n);
void *siu_calloc(size_t n, size_t size);
void *siu_realloc(void *p, size_t n);
void  siu_free(void *p);

char *siu_strdup(const char *s);
char *siu_strndup(const char *s, size_t n);

/* String intern pool: all Span file pointers, export names, and Proto names come from here;
 * its lifetime matches the compilation session, avoiding dangling pointers. */
typedef struct StrPool StrPool;

StrPool    *sp_new(void);
void        sp_free(StrPool *sp);
const char *sp_intern(StrPool *sp, const char *s);          /* returns NULL on failure */
const char *sp_intern_len(StrPool *sp, const char *s, size_t n);
size_t      sp_count(const StrPool *sp);

/* Signed 64-bit arithmetic overflow checks: return true on overflow, *out is not written */
bool i64_add_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_sub_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_mul_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_neg_overflow(int64_t a, int64_t *out);

/* Active only in -DSIU_MEM_STATS builds: print allocs/frees/live to stderr (called automatically via atexit).
 * Empty implementation in the default build. */
#ifdef __cplusplus
extern "C" {
#endif
void siu_mem_report(void);
#ifdef __cplusplus
}
#endif

#endif /* SIU_COMMON_H */
