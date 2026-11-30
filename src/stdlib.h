/* Siu 标准库注册表接口（docs/04）
 * 146 个函数 = 12 个全局内建 + 17 个模块的 134 个函数。
 * 每个函数一个 C 函数 + 一条 NativeEntry；参数校验统一走 nat_get_*。
 */
#ifndef SIU_STDLIB_H
#define SIU_STDLIB_H

#include <stdint.h>
#include <stdbool.h>
#include "status.h"
#include "value.h"
#include "diag.h"
#include "vm.h"

typedef struct NativeCall NativeCall;
typedef Status (*NativeFn)(NativeCall *c);

typedef struct NativeEntry {
    const char *module;
    const char *name;
    NativeFn    fn;          /* 绝不允许 NULL */
    int         min_args;
    int         max_args;    /* -1 = 无上限（变参） */
    bool        variadic;
    const char *signature;
    const char *returns;
    const char *failure;     /* "raise:SIU-E0515" / "status" / "none" */
    bool        mutates;
    int         doc_row;     /* docs/04 的编号 1..146 */
} NativeEntry;

struct NativeCall {
    VM         *vm;
    int         argc;
    const Value *argv;
    Value      *ret;         /* 成功后写入 */
    const Span *span;        /* 调用处 Span（可为 NULL） */
    const char *module;
    const char *name;
    int         call_depth;  /* 供诊断 */
};

/* ---- 注册表 ---- */
size_t             stdlib_count(void);
const NativeEntry *stdlib_entries(void);              /* 146 条，按 doc_row 升序 */
const NativeEntry *stdlib_find(const char *module, const char *name);
const NativeEntry *stdlib_builtin(int index);          /* 0..11 */
int                stdlib_builtin_index(const char *name); /* 未命中 -1 */
const char *const *stdlib_module_names(size_t *count);     /* 17 个内置模块 */
bool               stdlib_module_exists(const char *name);
bool               stdlib_all_have_fn(void);

/* 各模块注册表访问器（由对应 mod_*.c 实现） */
size_t mod_math_entries(const NativeEntry **out);
size_t mod_str_entries(const NativeEntry **out);
size_t mod_list_entries(const NativeEntry **out);
size_t mod_map_entries(const NativeEntry **out);
size_t mod_io_entries(const NativeEntry **out);
size_t mod_fs_entries(const NativeEntry **out);
size_t mod_path_entries(const NativeEntry **out);
size_t mod_json_entries(const NativeEntry **out);
size_t mod_time_entries(const NativeEntry **out);
size_t mod_rand_entries(const NativeEntry **out);
size_t mod_env_entries(const NativeEntry **out);
size_t mod_hash_entries(const NativeEntry **out);
size_t mod_re_entries(const NativeEntry **out);
size_t mod_os_entries(const NativeEntry **out);
size_t mod_fmt_entries(const NativeEntry **out);
size_t mod_test_entries(const NativeEntry **out);
size_t mod_diag_entries(const NativeEntry **out);

/* ---- 参数校验（失败即 E0515，消息含 module.name、第几个参数、期望、实际） ---- */
Status nat_get_value(NativeCall *c, int index, Value *out);
Status nat_get_str(NativeCall *c, int index, Str **out);
Status nat_get_int(NativeCall *c, int index, int64_t *out);
Status nat_get_num(NativeCall *c, int index, double *out);   /* int|float */
Status nat_get_bool(NativeCall *c, int index, bool *out);
Status nat_get_list(NativeCall *c, int index, List **out);
Status nat_get_map(NativeCall *c, int index, Map **out);
Status nat_get_fn(NativeCall *c, int index, Closure **out);

/* 参数个数校验（E0506） */
Status nat_check_arity(NativeCall *c, int min_args, int max_args);

/* 写返回值 / 抛错 */
void   nat_return(NativeCall *c, Value v);
void   nat_return_nil(NativeCall *c);
Status nat_raise(NativeCall *c, const char *code, const char *fmt, ...);

/* 便捷：从 argv 取原始值（不校验） */
const Value *nat_arg(const NativeCall *c, int index);

/* 供 mod_*.c 内部共用的整数/浮点/字符串输出助手 */
bool   siu_i64_to_str(int64_t v, char *buf, size_t cap);
bool   siu_f64_to_str(double v, char *buf, size_t cap);   /* 最短可往返且至少一位小数 */

#endif /* SIU_STDLIB_H */
