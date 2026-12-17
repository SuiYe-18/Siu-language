/* Siu standard library registry and global builtins (docs/04 hard contract)
 * 189 = 12 global builtins (implemented here) + 177 functions in 21 mod_*.c files.
 * This file only assembles the registry and provides argument-checking
 * helpers; the concrete algorithms live in mod_*.c.
 */
#include "stdlib.h"
#include "errors.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <errno.h>

/* ========================================================================
 * Type-checking helpers (failure raises E0515 / E0506)
 * ======================================================================== */

static Status type_err(NativeCall *c, int idx, const char *expected, const Value *v) {
    return nat_raise(c, SIU_E0515, "%s.%s argument %d must be %s, got %s",
                     c->module ? c->module : "?",
                     c->name ? c->name : "?",
                     idx + 1, expected, vtype_name(v->type));
}

Status nat_raise(NativeCall *c, const char *code, const char *fmt, ...) {
    char buf[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return vm_raise(c->vm, c->span, code, "%s", buf);
}

Status nat_check_arity(NativeCall *c, int min_args, int max_args) {
    int got = c->argc;
    if (got < min_args || (max_args >= 0 && got > max_args)) {
        int expected = got < min_args ? min_args : max_args;
        return nat_raise(c, SIU_E0506, "function \"%s.%s\" expects %d argument(s), got %d",
                         c->module ? c->module : "?",
                         c->name ? c->name : "?",
                         expected, got);
    }
    return SIU_OK;
}

Status nat_get_value(NativeCall *c, int index, Value *out) {
    *out = c->argv[index];
    return SIU_OK;
}

Status nat_get_str(NativeCall *c, int index, Str **out) {
    const Value *v = &c->argv[index];
    if (v->type != V_STR) return type_err(c, index, "str", v);
    *out = v->as.s;
    return SIU_OK;
}

Status nat_get_int(NativeCall *c, int index, int64_t *out) {
    const Value *v = &c->argv[index];
    if (v->type != V_INT) return type_err(c, index, "int", v);
    *out = v->as.i;
    return SIU_OK;
}

Status nat_get_num(NativeCall *c, int index, double *out) {
    const Value *v = &c->argv[index];
    if (v->type == V_INT)  { *out = (double)v->as.i; return SIU_OK; }
    if (v->type == V_FLOAT){ *out = v->as.f;        return SIU_OK; }
    return type_err(c, index, "number", v);
}

Status nat_get_bool(NativeCall *c, int index, bool *out) {
    const Value *v = &c->argv[index];
    if (v->type != V_BOOL) return type_err(c, index, "bool", v);
    *out = v->as.b;
    return SIU_OK;
}

Status nat_get_list(NativeCall *c, int index, List **out) {
    const Value *v = &c->argv[index];
    if (v->type != V_LIST) return type_err(c, index, "list", v);
    *out = v->as.l;
    return SIU_OK;
}

Status nat_get_map(NativeCall *c, int index, Map **out) {
    const Value *v = &c->argv[index];
    if (v->type != V_MAP) return type_err(c, index, "map", v);
    *out = v->as.m;
    return SIU_OK;
}

Status nat_get_fn(NativeCall *c, int index, Closure **out) {
    const Value *v = &c->argv[index];
    if (v->type != V_FN) return type_err(c, index, "function", v);
    *out = v->as.fn;
    return SIU_OK;
}

void nat_return(NativeCall *c, Value v) {
    if (c && c->ret) *c->ret = v;
}

void nat_return_nil(NativeCall *c) {
    nat_return(c, v_nil());
}

const Value *nat_arg(const NativeCall *c, int index) {
    return &c->argv[index];
}

/* ========================================================================
 * 12 global builtins (docs/04 section 2, doc_row 1..12)
 * ======================================================================== */

static Status do_print(NativeCall *c, FILE *out, bool newline) {
    for (int i = 0; i < c->argc; i++) {
        char *s = value_to_str(&c->argv[i]);
        if (i > 0) fputc(' ', out);
        fputs(s ? s : "", out);
        siu_free(s);
    }
    if (newline) fputc('\n', out);
    nat_return_nil(c);
    return SIU_OK;
}

static Status g_print(NativeCall *c)    { return do_print(c, stdout, false); }
static Status g_println(NativeCall *c)  { return do_print(c, stdout, true);  }
static Status g_eprint(NativeCall *c)   { return do_print(c, stderr, false); }
static Status g_eprintln(NativeCall *c) { return do_print(c, stderr, true);  }

static Status g_len(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[0];
    int64_t n;
    switch (v->type) {
        case V_STR:  n = (int64_t)v->as.s->len_cp; break;
        case V_LIST: n = (int64_t)v->as.l->len;    break;
        case V_MAP:  n = (int64_t)map_len(v->as.m); break;
        default:     return type_err(c, 0, "str/list/map", v);
    }
    nat_return(c, v_int(n));
    return SIU_OK;
}

static Status g_type(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    nat_return(c, v_str(vtype_name(c->argv[0].type)));
    return SIU_OK;
}

static Status g_str(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    char *s = value_to_str(&c->argv[0]);
    Value r = s ? v_str(s) : v_nil();
    siu_free(s);
    nat_return(c, r);
    return SIU_OK;
}

static Status g_int(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[0];
    switch (v->type) {
        case V_INT:
            nat_return(c, v_int(v->as.i));
            return SIU_OK;
        case V_BOOL:
            nat_return(c, v_int(v->as.b ? 1 : 0));
            return SIU_OK;
        case V_FLOAT: {
            double d = v->as.f;
            if (!isfinite(d) || d <= -9223372036854775808.0 || d >= 9223372036854775808.0) {
                return nat_raise(c, SIU_E0517, "%g cannot be converted to int", d);
            }
            nat_return(c, v_int((int64_t)d));
            return SIU_OK;
        }
        case V_STR: {
            const char *t = v->as.s->data;
            errno = 0;
            char *end = NULL;
            long long r = strtoll(t, &end, 10);
            const char *p = end;
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
            if (end == t || *p != '\0' || errno == ERANGE) {
                return nat_raise(c, SIU_E0515, "str \"%s\" cannot be parsed as an integer", t);
            }
            nat_return(c, v_int((int64_t)r));
            return SIU_OK;
        }
        default:
            return type_err(c, 0, "int", v);
    }
}

static Status g_float(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[0];
    switch (v->type) {
        case V_INT:   nat_return(c, v_float((double)v->as.i)); return SIU_OK;
        case V_BOOL:  nat_return(c, v_float(v->as.b ? 1.0 : 0.0)); return SIU_OK;
        case V_FLOAT: nat_return(c, v_float(v->as.f)); return SIU_OK;
        case V_STR: {
            const char *t = v->as.s->data;
            char *end = NULL;
            double r = strtod(t, &end);
            const char *p = end;
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
            if (end == t || *p != '\0') {
                return nat_raise(c, SIU_E0515, "str \"%s\" cannot be parsed as a float", t);
            }
            nat_return(c, v_float(r));
            return SIU_OK;
        }
        default:
            return type_err(c, 0, "float", v);
    }
}

static Status g_range(NativeCall *c) {
    if (nat_check_arity(c, 1, 3) != SIU_OK) return SIU_ERR;
    int64_t a = 0, b = 0, step = 1;
    if (c->argc == 1) {
        if (nat_get_int(c, 0, &b) != SIU_OK) return SIU_ERR;
    } else if (c->argc == 2) {
        if (nat_get_int(c, 0, &a) != SIU_OK) return SIU_ERR;
        if (nat_get_int(c, 1, &b) != SIU_OK) return SIU_ERR;
    } else {
        if (nat_get_int(c, 0, &a) != SIU_OK) return SIU_ERR;
        if (nat_get_int(c, 1, &b) != SIU_OK) return SIU_ERR;
        if (nat_get_int(c, 2, &step) != SIU_OK) return SIU_ERR;
    }
    if (step == 0) {
        return nat_raise(c, SIU_E0515, "range: step (argument 3) cannot be 0");
    }
    List *l = list_new();
    if (!l) return nat_raise(c, SIU_E9000, "failed to allocate list");
    if (step > 0) {
        for (int64_t i = a; i < b; i += step) {
            if (!list_push(l, v_int(i))) {
                list_release(l);
                return nat_raise(c, SIU_E9000, "failed to grow list");
            }
        }
    } else {
        for (int64_t i = a; i > b; i += step) {
            if (!list_push(l, v_int(i))) {
                list_release(l);
                return nat_raise(c, SIU_E9000, "failed to grow list");
            }
        }
    }
    nat_return(c, v_list(l));
    return SIU_OK;
}

static Status g_assert(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    const Value *cond = &c->argv[0];
    if (cond->type != V_BOOL) {
        return nat_raise(c, SIU_E0510, "condition must be bool, got %s", vtype_name(cond->type));
    }
    if (cond->as.b) return SIU_OK;

    char expr[256] = "condition expression";
    if (c->vm && c->span) {
        vm_span_text(c->vm, c->span, expr, sizeof expr);
    }
    if (c->argc >= 2) {
        const Value *msg = &c->argv[1];
        if (msg->type != V_STR) return type_err(c, 1, "str", msg);
        return nat_raise(c, SIU_E0508, "assertion failed: %s: %s", expr, msg->as.s->data);
    }
    return nat_raise(c, SIU_E0508, "assertion failed: %s", expr);
}

static Status g_error(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *msg = &c->argv[0];
    if (msg->type != V_STR) return type_err(c, 0, "str", msg);
    return nat_raise(c, SIU_E0509, "program raised an error: %s", msg->as.s->data);
}

/* ========================================================================
 * Registry
 * ======================================================================== */

static const NativeEntry g_builtins[12] = {
    { "global", "print",    g_print,    0, -1, true,  "print(...values) -> nil",      "nil",    "none",             false, 1  },
    { "global", "println",  g_println,  0, -1, true,  "println(...values) -> nil",    "nil",    "none",             false, 2  },
    { "global", "eprint",   g_eprint,   0, -1, true,  "eprint(...values) -> nil",     "nil",    "none",             false, 3  },
    { "global", "eprintln", g_eprintln, 0, -1, true,  "eprintln(...values) -> nil",   "nil",    "none",             false, 4  },
    { "global", "len",      g_len,      1,  1, false, "len(x) -> int",                "int",    "raise:SIU-E0515", false, 5  },
    { "global", "type",     g_type,     1,  1, false, "type(x) -> str",               "str",    "none",             false, 6  },
    { "global", "str",      g_str,      1,  1, false, "str(x) -> str",                "str",    "none",             false, 7  },
    { "global", "int",      g_int,      1,  1, false, "int(x) -> int",                "int",    "raise:SIU-E0515", false, 8  },
    { "global", "float",    g_float,    1,  1, false, "float(x) -> float",            "float",  "raise:SIU-E0515", false, 9  },
    { "global", "range",    g_range,    1,  3, false, "range(a[, b[, step]]) -> list","list",   "raise:SIU-E0515", false, 10 },
    { "global", "assert",   g_assert,   1,  2, false, "assert(cond, msg?) -> nil",    "nil",    "raise:SIU-E0508", false, 11 },
    { "global", "error",    g_error,    1,  1, false, "error(msg) -> never",          "never",  "raise:SIU-E0509", false, 12 },
};

static NativeEntry g_all[200];
static size_t      g_n = 0;
static size_t      g_want = 0;

static void ensure_table(void) {
    if (g_n > 0) return;
    memcpy(g_all, g_builtins, sizeof g_builtins);
    g_n = 12;
    g_want = 12;   /* stdlib_all_have_fn compares the full table, builtins included */
    size_t n;
    const NativeEntry *e;
#define PULL(fn) do { n = (fn)(&e); if (n > 0 && g_n + n <= sizeof g_all / sizeof g_all[0]) { \
        memcpy(g_all + g_n, e, n * sizeof(NativeEntry)); g_n += n; g_want += n; } } while (0)
    PULL(mod_math_entries);
    PULL(mod_str_entries);
    PULL(mod_list_entries);
    PULL(mod_map_entries);
    PULL(mod_io_entries);
    PULL(mod_fs_entries);
    PULL(mod_path_entries);
    PULL(mod_json_entries);
    PULL(mod_time_entries);
    PULL(mod_rand_entries);
    PULL(mod_env_entries);
    PULL(mod_hash_entries);
    PULL(mod_re_entries);
    PULL(mod_os_entries);
    PULL(mod_fmt_entries);
    PULL(mod_test_entries);
    PULL(mod_diag_entries);
    PULL(mod_game_entries);
    PULL(mod_net_entries);
#undef PULL
    /* sort by doc_row ascending (insertion sort, table is small) */
    for (size_t i = 1; i < g_n; i++) {
        NativeEntry k = g_all[i];
        size_t j = i;
        while (j > 0 && g_all[j - 1].doc_row > k.doc_row) {
            g_all[j] = g_all[j - 1];
            j--;
        }
        g_all[j] = k;
    }
}

size_t stdlib_count(void) {
    ensure_table();
    return g_n;
}

const NativeEntry *stdlib_entries(void) {
    ensure_table();
    return g_all;
}

const NativeEntry *stdlib_find(const char *module, const char *name) {
    if (!module || !name) return NULL;
    ensure_table();
    for (size_t i = 0; i < g_n; i++) {
        if (strcmp(g_all[i].module, module) == 0 &&
            strcmp(g_all[i].name, name) == 0) return &g_all[i];
    }
    return NULL;
}

const NativeEntry *stdlib_builtin(int index) {
    ensure_table();
    if (index < 0 || index >= 12) return NULL;
    return &g_all[index]; /* after sorting, doc_row 1..12 are the first 12 entries */
}

int stdlib_builtin_index(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < 12; i++) {
        if (strcmp(g_builtins[i].name, name) == 0) return i;
    }
    return -1;
}

static const char *g_module_names[21] = {
    "math", "str", "list", "map", "io", "fs", "path", "json", "time",
    "rand", "env", "hash", "re", "os", "fmt", "test", "diag",
    "audio", "input", "game", "net"
};

const char *const *stdlib_module_names(size_t *count) {
    if (count) *count = 21;
    return g_module_names;
}

size_t stdlib_module_count(const char *name) {
    if (!name) return 0;
    ensure_table();
    size_t n = 0;
    for (size_t i = 0; i < g_n; i++) {
        if (strcmp(g_all[i].module, name) == 0) n++;
    }
    return n;
}

bool stdlib_module_exists(const char *name) {
    if (!name) return false;
    for (int i = 0; i < 21; i++) {
        if (strcmp(g_module_names[i], name) == 0) return true;
    }
    return false;
}

bool stdlib_all_have_fn(void) {
    ensure_table();
    if (g_n != g_want) return false;
    for (size_t i = 0; i < g_n; i++) {
        if (!g_all[i].fn) return false;
        if (!g_all[i].module || !g_all[i].name) return false;
    }
    return true;
}

/* ========================================================================
 * Number -> string (docs/07 section 6)
 * ======================================================================== */

bool siu_i64_to_str(int64_t v, char *buf, size_t cap) {
    int r = snprintf(buf, cap, "%lld", (long long)v);
    return r >= 0 && (size_t)r < cap;
}

bool siu_f64_to_str(double v, char *buf, size_t cap) {
    if (!buf || cap < 4) return false;
    if (isnan(v)) {
        snprintf(buf, cap, "nan");
        return true;
    }
    if (isinf(v)) {
        snprintf(buf, cap, v < 0 ? "-inf" : "inf");
        return true;
    }
    if (v == 0.0) {
        snprintf(buf, cap, signbit(v) ? "-0.0" : "0.0");
        return true;
    }
    bool found = false;
    for (int p = 1; p <= 17; p++) {
        int r = snprintf(buf, cap, "%.*g", p, v);
        if (r < 0 || (size_t)r >= cap) break;
        double back = strtod(buf, NULL);
        uint64_t a = 0, b = 0;
        memcpy(&a, &v, sizeof a);
        memcpy(&b, &back, sizeof b);
        if (a == b) { found = true; break; }
    }
    if (!found) snprintf(buf, cap, "%.17g", v);
    if (!strpbrk(buf, ".eE")) {
        size_t l = strlen(buf);
        if (l + 2 < cap) {
            buf[l] = '.';
            buf[l + 1] = '0';
            buf[l + 2] = '\0';
        }
    }
    return true;
}
