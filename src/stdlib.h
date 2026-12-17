/* Siu standard library registry interface (docs/04)
 * 189 functions = 12 global builtins + 177 functions in 21 modules.
 * One C function plus one NativeEntry per function; argument checking goes
 * through the nat_get_* helpers.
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
    NativeFn    fn;          /* never NULL */
    int         min_args;
    int         max_args;    /* -1 = no upper bound (variadic) */
    bool        variadic;
    const char *signature;
    const char *returns;
    const char *failure;     /* "raise:SIU-E0515" / "status" / "none" */
    bool        mutates;
    int         doc_row;     /* numbering 1..146 in docs/04 */
} NativeEntry;

struct NativeCall {
    VM         *vm;
    int         argc;
    const Value *argv;
    Value      *ret;         /* written on success */
    const Span *span;        /* Span at the call site (may be NULL) */
    const char *module;
    const char *name;
    int         call_depth;  /* for diagnostics */
};

/* ---- Registry ---- */
size_t             stdlib_count(void);
const NativeEntry *stdlib_entries(void);              /* 146 entries, sorted by doc_row ascending */
const NativeEntry *stdlib_find(const char *module, const char *name);
const NativeEntry *stdlib_builtin(int index);          /* 0..11 */
int                stdlib_builtin_index(const char *name); /* -1 on miss */
const char *const *stdlib_module_names(size_t *count);     /* 20 built-in modules */
bool               stdlib_module_exists(const char *name);
size_t             stdlib_module_count(const char *name);  /* exported functions; 0 = not in this build */
bool               stdlib_all_have_fn(void);

/* Per-module registry accessors (implemented in the corresponding mod_*.c) */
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
size_t mod_game_entries(const NativeEntry **out);
size_t mod_net_entries(const NativeEntry **out);

/* ---- Argument checking (failure raises E0515; message includes module.name, argument index, expected, got) ---- */
Status nat_get_value(NativeCall *c, int index, Value *out);
Status nat_get_str(NativeCall *c, int index, Str **out);
Status nat_get_int(NativeCall *c, int index, int64_t *out);
Status nat_get_num(NativeCall *c, int index, double *out);   /* int|float */
Status nat_get_bool(NativeCall *c, int index, bool *out);
Status nat_get_list(NativeCall *c, int index, List **out);
Status nat_get_map(NativeCall *c, int index, Map **out);
Status nat_get_fn(NativeCall *c, int index, Closure **out);

/* Arity check (E0506) */
Status nat_check_arity(NativeCall *c, int min_args, int max_args);

/* Write return value / raise error */
void   nat_return(NativeCall *c, Value v);
void   nat_return_nil(NativeCall *c);
Status nat_raise(NativeCall *c, const char *code, const char *fmt, ...);

/* Convenience: take the raw value from argv (no checking) */
const Value *nat_arg(const NativeCall *c, int index);

/* Shared integer / float / string output helpers for internal use in mod_*.c */
bool   siu_i64_to_str(int64_t v, char *buf, size_t cap);
bool   siu_f64_to_str(double v, char *buf, size_t cap);   /* shortest round trip, at least one decimal digit */

#endif /* SIU_STDLIB_H */
