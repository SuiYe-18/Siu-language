/* Siu 公共基础设施：内存、字符串、字符串驻留池。
 * 约定：所有 siu_* 分配函数在失败时返回 NULL，调用方必须把 NULL 转为 SIU-E9000（内存不足），
 * 绝不解引用 NULL，也绝不 abort。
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

/* 字符串驻留池：所有 Span 的 file 指针、导出名、Proto 名字都来自这里，
 * 生命周期与编译会话一致，避免悬垂指针。 */
typedef struct StrPool StrPool;

StrPool    *sp_new(void);
void        sp_free(StrPool *sp);
const char *sp_intern(StrPool *sp, const char *s);          /* 失败返回 NULL */
const char *sp_intern_len(StrPool *sp, const char *s, size_t n);
size_t      sp_count(const StrPool *sp);

/* 有符号 64 位运算溢出检查：溢出返回 true，*out 不被写入 */
bool i64_add_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_sub_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_mul_overflow(int64_t a, int64_t b, int64_t *out);
bool i64_neg_overflow(int64_t a, int64_t *out);

/* 仅 -DSIU_MEM_STATS 构建有效：打印 allocs/frees/live 到 stderr（atexit 自动调用）。
 * 默认构建里为空实现。 */
#ifdef __cplusplus
extern "C" {
#endif
void siu_mem_report(void);
#ifdef __cplusplus
}
#endif

#endif /* SIU_COMMON_H */
