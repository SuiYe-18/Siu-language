/* mod_math.c — math 模块（docs/04 §3，doc_row 13..32，共 20 个函数）。
 *
 * 函数清单与失败码：
 *   13 abs      14 min      15 max      16 floor    17 ceil
 *   18 round    19 trunc    20 sqrt     21 pow      22 exp
 *   23 ln       24 log10   25 log2     26 sin      27 cos
 *   28 tan      29 atan2   30 hypot    31 clamp    32 sign
 * 失败出口：参数类型/取值非法 → E0515；int 溢出 → E0511。
 * 所有权：argv 为借用；返回值通过 nat_return 转移所有权给调用方栈。
 */
#include "stdlib.h"
#include "errors.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* int64 边界（double 表示）：与 g_int 保持一致的溢出判定 */
#define I64_MAX_AS_DBL  (9223372036854775808.0)
#define I64_MIN_AS_DBL  (-9223372036854775808.0)

/* 把 double 安全转 int64；越界/非有限 → E0511 */
static Status double_to_i64(NativeCall *c, double d, Value *out, const char *fn) {
    if (!isfinite(d) || d >= I64_MAX_AS_DBL || d <= I64_MIN_AS_DBL) {
        return nat_raise(c, SIU_E0511, "math.%s(%g) 超出 int64 范围", fn, d);
    }
    *out = v_int((int64_t)d);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 13 abs(x) -> int|float                                              */
/* ------------------------------------------------------------------ */
static Status fn_abs(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) {
        if (x->as.i == INT64_MIN) {
            return nat_raise(c, SIU_E0511,
                             "math.abs(%lld) 溢出：int 无法表示 -2^63 的绝对值",
                             (long long)x->as.i);
        }
        nat_return(c, v_int(x->as.i < 0 ? -x->as.i : x->as.i));
        return SIU_OK;
    }
    if (x->type == V_FLOAT) {
        nat_return(c, v_float(fabs(x->as.f)));
        return SIU_OK;
    }
    return nat_raise(c, SIU_E0515,
                     "math.abs 的第 1 个参数必须是 number，实际是 %s",
                     vtype_name(x->type));
}

/* ------------------------------------------------------------------ */
/* 14 min(a, b) / 15 max(a, b) -> int|float|str                        */
/* ------------------------------------------------------------------ */
static Status do_minmax(NativeCall *c, bool is_max) {
    const Value *a = &c->argv[0];
    const Value *b = &c->argv[1];
    if (a->type != b->type) {
        return nat_raise(c, SIU_E0515,
                         "%s 的两个参数必须同类型，实际是 %s 和 %s",
                         is_max ? "math.max" : "math.min",
                         vtype_name(a->type), vtype_name(b->type));
    }
    bool a_wins;
    switch (a->type) {
        case V_INT:   a_wins = (a->as.i < b->as.i); break;
        case V_FLOAT: a_wins = (a->as.f < b->as.f); break;
        case V_STR:   a_wins = (strcmp(a->as.s->data, b->as.s->data) < 0); break;
        default:
            return nat_raise(c, SIU_E0515,
                             "%s 只支持 int/float/str，实际是 %s",
                             is_max ? "math.max" : "math.min",
                             vtype_name(a->type));
    }
    if (is_max) a_wins = !a_wins;
    /* 直接转移 argv 中选中值的所有权（栈上一份引用随返回值回到调用方） */
    nat_return(c, a_wins ? *a : *b);
    return SIU_OK;
}
static Status fn_min(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    return do_minmax(c, false);
}
static Status fn_max(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    return do_minmax(c, true);
}

/* ------------------------------------------------------------------ */
/* 16 floor / 17 ceil / 18 round / 19 trunc -> int                     */
/* ------------------------------------------------------------------ */
static Status fn_floor(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) { nat_return(c, v_int(x->as.i)); return SIU_OK; }
    if (x->type != V_FLOAT) {
        return nat_raise(c, SIU_E0515,
                         "math.floor 的第 1 个参数必须是 number，实际是 %s",
                         vtype_name(x->type));
    }
    Value r;
    Status st = double_to_i64(c, floor(x->as.f), &r, "floor");
    if (st != SIU_OK) return st;
    nat_return(c, r);
    return SIU_OK;
}

static Status fn_ceil(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) { nat_return(c, v_int(x->as.i)); return SIU_OK; }
    if (x->type != V_FLOAT) {
        return nat_raise(c, SIU_E0515,
                         "math.ceil 的第 1 个参数必须是 number，实际是 %s",
                         vtype_name(x->type));
    }
    Value r;
    Status st = double_to_i64(c, ceil(x->as.f), &r, "ceil");
    if (st != SIU_OK) return st;
    nat_return(c, r);
    return SIU_OK;
}

/* round：.5 远离零（2.5→3，-2.5→-3） */
static Status fn_round(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) { nat_return(c, v_int(x->as.i)); return SIU_OK; }
    if (x->type != V_FLOAT) {
        return nat_raise(c, SIU_E0515,
                         "math.round 的第 1 个参数必须是 number，实际是 %s",
                         vtype_name(x->type));
    }
    double d = x->as.f;
    double s = d < 0 ? -1.0 : 1.0;
    double r = s * floor(fabs(d) + 0.5);
    Value out;
    Status st = double_to_i64(c, r, &out, "round");
    if (st != SIU_OK) return st;
    nat_return(c, out);
    return SIU_OK;
}

static Status fn_trunc(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) { nat_return(c, v_int(x->as.i)); return SIU_OK; }
    if (x->type != V_FLOAT) {
        return nat_raise(c, SIU_E0515,
                         "math.trunc 的第 1 个参数必须是 number，实际是 %s",
                         vtype_name(x->type));
    }
    Value r;
    Status st = double_to_i64(c, trunc(x->as.f), &r, "trunc");
    if (st != SIU_OK) return st;
    nat_return(c, r);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 20 sqrt(x) -> float                                                 */
/* ------------------------------------------------------------------ */
static Status fn_sqrt(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    if (d < 0) {
        return nat_raise(c, SIU_E0515, "math.sqrt 的参数不能为负，实际是 %g", d);
    }
    nat_return(c, v_float(sqrt(d)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 21 pow(a, b) / 22 exp(x) -> float（溢出得 inf，不报错）             */
/* ------------------------------------------------------------------ */
static Status fn_pow(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    double a, b;
    if (nat_get_num(c, 0, &a) != SIU_OK) return SIU_ERR;
    if (nat_get_num(c, 1, &b) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(pow(a, b)));
    return SIU_OK;
}

static Status fn_exp(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(exp(d)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 23 ln / 24 log10 / 25 log2 -> float（x<=0 → E0515）                 */
/* ------------------------------------------------------------------ */
static Status do_log(NativeCall *c, double (*f)(double), const char *name) {
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    if (d <= 0) {
        return nat_raise(c, SIU_E0515, "math.%s 的参数必须大于 0，实际是 %g",
                         name, d);
    }
    nat_return(c, v_float(f(d)));
    return SIU_OK;
}
static Status fn_ln(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    return do_log(c, log, "ln");
}
static Status fn_log10(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    return do_log(c, log10, "log10");
}
static Status fn_log2(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    return do_log(c, log2, "log2");
}

/* ------------------------------------------------------------------ */
/* 26 sin / 27 cos / 28 tan -> float（弧度制）                         */
/* ------------------------------------------------------------------ */
static Status fn_sin(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(sin(d)));
    return SIU_OK;
}
static Status fn_cos(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(cos(d)));
    return SIU_OK;
}
static Status fn_tan(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(tan(d)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 29 atan2(y, x) / 30 hypot(a, b) -> float                            */
/* ------------------------------------------------------------------ */
static Status fn_atan2(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    double y, x;
    if (nat_get_num(c, 0, &y) != SIU_OK) return SIU_ERR;
    if (nat_get_num(c, 1, &x) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(atan2(y, x)));
    return SIU_OK;
}
static Status fn_hypot(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    double a, b;
    if (nat_get_num(c, 0, &a) != SIU_OK) return SIU_ERR;
    if (nat_get_num(c, 1, &b) != SIU_OK) return SIU_ERR;
    nat_return(c, v_float(hypot(a, b)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 31 clamp(x, lo, hi) -> int|float（三参同类型，lo>hi → E0515）        */
/* ------------------------------------------------------------------ */
static Status fn_clamp(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    const Value *lo = &c->argv[1];
    const Value *hi = &c->argv[2];
    if (x->type != lo->type || x->type != hi->type) {
        return nat_raise(c, SIU_E0515,
                         "math.clamp 的三个参数必须同类型，实际是 %s/%s/%s",
                         vtype_name(x->type), vtype_name(lo->type),
                         vtype_name(hi->type));
    }
    if (x->type == V_INT) {
        if (lo->as.i > hi->as.i) {
            return nat_raise(c, SIU_E0515,
                             "math.clamp 的下界 %lld 大于上界 %lld",
                             (long long)lo->as.i, (long long)hi->as.i);
        }
        int64_t r = x->as.i;
        if (r < lo->as.i) r = lo->as.i;
        if (r > hi->as.i) r = hi->as.i;
        nat_return(c, v_int(r));
        return SIU_OK;
    }
    if (x->type == V_FLOAT) {
        if (lo->as.f > hi->as.f) {
            return nat_raise(c, SIU_E0515,
                             "math.clamp 的下界 %g 大于上界 %g",
                             lo->as.f, hi->as.f);
        }
        double r = x->as.f;
        if (r < lo->as.f) r = lo->as.f;
        if (r > hi->as.f) r = hi->as.f;
        nat_return(c, v_float(r));
        return SIU_OK;
    }
    return nat_raise(c, SIU_E0515,
                     "math.clamp 的参数必须是 int 或 float，实际是 %s",
                     vtype_name(x->type));
}

/* ------------------------------------------------------------------ */
/* 32 sign(x) -> int（nan → 0）                                        */
/* ------------------------------------------------------------------ */
static Status fn_sign(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    int s;
    if (x->type == V_INT) {
        s = (x->as.i > 0) ? 1 : (x->as.i < 0 ? -1 : 0);
    } else if (x->type == V_FLOAT) {
        double d = x->as.f;
        if (isnan(d)) s = 0;
        else s = (d > 0) ? 1 : (d < 0 ? -1 : 0);
    } else {
        return nat_raise(c, SIU_E0515,
                         "math.sign 的第 1 个参数必须是 number，实际是 %s",
                         vtype_name(x->type));
    }
    nat_return(c, v_int(s));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 注册表                                                               */
/* ------------------------------------------------------------------ */
static const NativeEntry entries[] = {
    {"math", "abs",     fn_abs,     1, 1, false, "abs(x) -> int|float",          "int|float",      "raise:SIU-E0515", false, 13},
    {"math", "min",     fn_min,     2, 2, false, "min(a, b) -> int|float|str",   "int|float|str",  "raise:SIU-E0515", false, 14},
    {"math", "max",     fn_max,     2, 2, false, "max(a, b) -> int|float|str",   "int|float|str",  "raise:SIU-E0515", false, 15},
    {"math", "floor",   fn_floor,   1, 1, false, "floor(x) -> int",              "int",            "raise:SIU-E0515", false, 16},
    {"math", "ceil",    fn_ceil,    1, 1, false, "ceil(x) -> int",               "int",            "raise:SIU-E0515", false, 17},
    {"math", "round",   fn_round,   1, 1, false, "round(x) -> int",              "int",            "raise:SIU-E0515", false, 18},
    {"math", "trunc",   fn_trunc,   1, 1, false, "trunc(x) -> int",              "int",            "raise:SIU-E0515", false, 19},
    {"math", "sqrt",    fn_sqrt,    1, 1, false, "sqrt(x) -> float",             "float",          "raise:SIU-E0515", false, 20},
    {"math", "pow",     fn_pow,     2, 2, false, "pow(a, b) -> float",           "float",          "raise:SIU-E0515", false, 21},
    {"math", "exp",     fn_exp,     1, 1, false, "exp(x) -> float",              "float",          "raise:SIU-E0515", false, 22},
    {"math", "ln",      fn_ln,      1, 1, false, "ln(x) -> float",               "float",          "raise:SIU-E0515", false, 23},
    {"math", "log10",   fn_log10,   1, 1, false, "log10(x) -> float",            "float",          "raise:SIU-E0515", false, 24},
    {"math", "log2",    fn_log2,    1, 1, false, "log2(x) -> float",             "float",          "raise:SIU-E0515", false, 25},
    {"math", "sin",     fn_sin,     1, 1, false, "sin(x) -> float",              "float",          "raise:SIU-E0515", false, 26},
    {"math", "cos",     fn_cos,     1, 1, false, "cos(x) -> float",              "float",          "raise:SIU-E0515", false, 27},
    {"math", "tan",     fn_tan,     1, 1, false, "tan(x) -> float",              "float",          "raise:SIU-E0515", false, 28},
    {"math", "atan2",   fn_atan2,   2, 2, false, "atan2(y, x) -> float",         "float",          "raise:SIU-E0515", false, 29},
    {"math", "hypot",   fn_hypot,   2, 2, false, "hypot(a, b) -> float",         "float",          "raise:SIU-E0515", false, 30},
    {"math", "clamp",   fn_clamp,   3, 3, false, "clamp(x, lo, hi) -> int|float","int|float",      "raise:SIU-E0515", false, 31},
    {"math", "sign",    fn_sign,    1, 1, false, "sign(x) -> int",               "int",            "raise:SIU-E0515", false, 32},
};

size_t mod_math_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof(entries) / sizeof(entries[0]);
}
