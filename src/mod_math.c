/* mod_math.c - math module (docs/04 §3, doc_row 13..32, 20 functions).
 *
 * Function list and failure codes:
 *   13 abs      14 min      15 max      16 floor    17 ceil
 *   18 round    19 trunc    20 sqrt     21 pow      22 exp
 *   23 ln       24 log10   25 log2     26 sin      27 cos
 *   28 tan      29 atan2   30 hypot    31 clamp    32 sign
 * Failure exits: invalid argument type/value -> E0515; int overflow -> E0511.
 * Ownership: argv are borrowed; the return value transfers ownership to the caller's stack via nat_return.
 */
#include "stdlib.h"
#include "errors.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* int64 bounds (double representation): overflow check consistent with g_int */
#define I64_MAX_AS_DBL  (9223372036854775808.0)
#define I64_MIN_AS_DBL  (-9223372036854775808.0)

/* Safely convert double to int64; out of range/non-finite -> E0511 */
static Status double_to_i64(NativeCall *c, double d, Value *out, const char *fn) {
    if (!isfinite(d) || d >= I64_MAX_AS_DBL || d <= I64_MIN_AS_DBL) {
        return nat_raise(c, SIU_E0511, "math.%s(%g) is out of int64 range", fn, d);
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
                             "math.abs(%lld) overflow: int cannot represent the absolute value of -2^63",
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
                     "math.abs: argument 1 must be a number, got %s",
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
                         "%s: both arguments must have the same type, got %s and %s",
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
                             "%s supports only int/float/str, got %s",
                             is_max ? "math.max" : "math.min",
                             vtype_name(a->type));
    }
    if (is_max) a_wins = !a_wins;
    /* Transfer ownership of the selected argv value directly (one stack reference returns to the caller with the result) */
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
                         "math.floor: argument 1 must be a number, got %s",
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
                         "math.ceil: argument 1 must be a number, got %s",
                         vtype_name(x->type));
    }
    Value r;
    Status st = double_to_i64(c, ceil(x->as.f), &r, "ceil");
    if (st != SIU_OK) return st;
    nat_return(c, r);
    return SIU_OK;
}

/* round: .5 rounds away from zero (2.5 -> 3, -2.5 -> -3) */
static Status fn_round(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    if (x->type == V_INT) { nat_return(c, v_int(x->as.i)); return SIU_OK; }
    if (x->type != V_FLOAT) {
        return nat_raise(c, SIU_E0515,
                         "math.round: argument 1 must be a number, got %s",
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
                         "math.trunc: argument 1 must be a number, got %s",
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
        return nat_raise(c, SIU_E0515, "math.sqrt: argument must not be negative, got %g", d);
    }
    nat_return(c, v_float(sqrt(d)));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 21 pow(a, b) / 22 exp(x) -> float (overflow yields inf, no error)      */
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
/* 23 ln / 24 log10 / 25 log2 -> float (x<=0 -> E0515)                  */
/* ------------------------------------------------------------------ */
static Status do_log(NativeCall *c, double (*f)(double), const char *name) {
    double d;
    if (nat_get_num(c, 0, &d) != SIU_OK) return SIU_ERR;
    if (d <= 0) {
        return nat_raise(c, SIU_E0515, "math.%s: argument must be greater than 0, got %g",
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
/* 26 sin / 27 cos / 28 tan -> float (radians)                         */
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
/* 31 clamp(x, lo, hi) -> int|float (three args same type, lo>hi -> E0515) */
/* ------------------------------------------------------------------ */
static Status fn_clamp(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    const Value *x = &c->argv[0];
    const Value *lo = &c->argv[1];
    const Value *hi = &c->argv[2];
    if (x->type != lo->type || x->type != hi->type) {
        return nat_raise(c, SIU_E0515,
                         "math.clamp: all three arguments must have the same type, got %s/%s/%s",
                         vtype_name(x->type), vtype_name(lo->type),
                         vtype_name(hi->type));
    }
    if (x->type == V_INT) {
        if (lo->as.i > hi->as.i) {
            return nat_raise(c, SIU_E0515,
                             "math.clamp: lower bound %lld is greater than upper bound %lld",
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
                             "math.clamp: lower bound %g is greater than upper bound %g",
                             lo->as.f, hi->as.f);
        }
        double r = x->as.f;
        if (r < lo->as.f) r = lo->as.f;
        if (r > hi->as.f) r = hi->as.f;
        nat_return(c, v_float(r));
        return SIU_OK;
    }
    return nat_raise(c, SIU_E0515,
                     "math.clamp: arguments must be int or float, got %s",
                     vtype_name(x->type));
}

/* ------------------------------------------------------------------ */
/* 32 sign(x) -> int (nan -> 0)                                        */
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
                         "math.sign: argument 1 must be a number, got %s",
                         vtype_name(x->type));
    }
    nat_return(c, v_int(s));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* Registry                                                             */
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
