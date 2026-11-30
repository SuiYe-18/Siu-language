/* mod_list.c — list 模块（docs/04 §5，doc_row 51..70，共 20 个函数）。
 *
 * 函数清单：
 *   51 push 52 pop 53 insert 54 remove_at 55 clear 56 index_of 57 contains
 *   58 slice 59 concat 60 reverse 61 sort 62 sort_by 63 map 64 filter
 *   65 reduce 66 each 67 any 68 all 69 unique 70 flatten
 *
 * 约定：
 *  - push/pop/insert/remove_at/clear 为【原地】；slice/reverse/sort/... 返回新列表。
 *  - 排序为稳定 O(n log n)（自底向上归并排序）。
 *  - 回调经 vm_call_value 调用；实参先 value_retain：Siu 闭包的帧接管这些引用，
 *    原生闭包借用、由本文件负责释放。
 */
#include "stdlib.h"
#include "errors.h"

#include <string.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* 回调辅助                                                            */
/* ------------------------------------------------------------------ */

static int cb_arity_of(Closure *cl) {
    if (cl->proto) return cl->proto->arity;
    if (cl->native) return cl->native->min_args;
    return 1;
}

/* 调 fn(argc, argv)，成功返回 SIU_OK 且 *out 归调用方所有。
 * retained：调用方已对 argv 各元素 value_retain；若 callee 是原生闭包，
 * 本函数在返回前把这些 retain 释放掉。 */
static Status invoke_cb(NativeCall *c, Closure *cl, int argc, Value *argv,
                        Value *out) {
    Status st = vm_call_value(c->vm, v_closure(cl), argc, argv, c->span, out);
    if (cl->native) {
        for (int i = 0; i < argc; i++) value_release(argv[i]);
    }
    return st;
}

/* 准备回调实参：0 = 元素值（retain），1 = 下标（按需） */
static int cb_prepare_args(Closure *cl, const Value *elem, size_t idx,
                           Value *argv) {
    int arity = cb_arity_of(cl);
    argv[0] = *elem;
    value_retain(argv[0]);
    if (arity >= 2) {
        argv[1] = v_int((int64_t)idx);
        return 2;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 51 push / 52 pop / 53 insert / 54 remove_at / 55 clear              */
/* ------------------------------------------------------------------ */
static Status fn_push(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    /* argv 是【借用】：本函数要把 v 长期存进列表，必须自行 retain 一份；
     * VM 在原生调用返回后会释放它弹栈时持有的那份引用。 */
    Value v = c->argv[1];
    value_retain(v);
    if (!list_push(l, v)) {
        value_release(v);
        return nat_raise(c, SIU_E9000, "列表扩容失败");
    }
    nat_return(c, v_int((int64_t)l->len));
    return SIU_OK;
}

static Status fn_pop(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (l->len == 0) {
        return nat_raise(c, SIU_E0503, "list.pop 不能对空列表调用（长度 0）");
    }
    Value v = list_remove_at(l, l->len - 1); /* 所有权转移给返回值 */
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_insert(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    List *l;
    int64_t idx;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &idx) != SIU_OK) return SIU_ERR;
    if (idx < 0 || (size_t)idx > l->len) {
        return nat_raise(c, SIU_E0503,
                         "list.insert 的索引 %lld 超出范围（长度 %d，有效 0..%d）",
                         (long long)idx, (int)l->len, (int)l->len);
    }
    Value v = c->argv[2];
    value_retain(v);   /* argv 借用：长期存入列表需自 retain */
    if (!list_insert(l, (size_t)idx, v)) {
        value_release(v);
        return nat_raise(c, SIU_E9000, "列表扩容失败");
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_remove_at(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    int64_t idx;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &idx) != SIU_OK) return SIU_ERR;
    if (idx < 0 || (size_t)idx >= l->len) {
        return nat_raise(c, SIU_E0503,
                         "list.remove_at 的索引 %lld 超出范围（长度 %d，有效 0..%d）",
                         (long long)idx, (int)l->len, (int)(l->len - 1));
    }
    Value v = list_remove_at(l, (size_t)idx);
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_clear(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    list_clear(l);
    nat_return_nil(c);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 56 index_of / 57 contains                                           */
/* ------------------------------------------------------------------ */
static Status fn_index_of(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[1];
    for (size_t i = 0; i < l->len; i++) {
        if (value_equal(&l->items[i], v)) {
            nat_return(c, v_int((int64_t)i));
            return SIU_OK;
        }
    }
    nat_return(c, v_int(-1));
    return SIU_OK;
}

static Status fn_contains(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    const Value *v = &c->argv[1];
    bool found = false;
    for (size_t i = 0; i < l->len; i++) {
        if (value_equal(&l->items[i], v)) { found = true; break; }
    }
    nat_return(c, v_bool(found));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 复制一个列表元素到新列表（retain 后移交）                            */
/* ------------------------------------------------------------------ */
static Status push_retained(NativeCall *c, List *out, const Value *v) {
    Value copy = *v;
    value_retain(copy);
    if (!list_push(out, copy)) {
        value_release(copy);
        list_release(out);
        return nat_raise(c, SIU_E9000, "列表扩容失败");
    }
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 58 slice / 59 concat / 60 reverse                                   */
/* ------------------------------------------------------------------ */
static Status fn_slice(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    List *l;
    int64_t start, end;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &start) != SIU_OK) return SIU_ERR;
    end = (int64_t)l->len;
    if (c->argc >= 3 && nat_get_int(c, 2, &end) != SIU_OK) return SIU_ERR;

    size_t len = l->len;
    if (start < 0) start = 0;
    if ((size_t)start > len) start = (int64_t)len;
    if (end < 0) end = 0;
    if ((size_t)end > len) end = (int64_t)len;

    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    if (start <= end) {
        for (int64_t i = start; i < end; i++) {
            Status st = push_retained(c, out, &l->items[(size_t)i]);
            if (st != SIU_OK) return st;
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_concat(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *a, *b;
    if (nat_get_list(c, 0, &a) != SIU_OK) return SIU_ERR;
    if (nat_get_list(c, 1, &b) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < a->len; i++) {
        Status st = push_retained(c, out, &a->items[i]);
        if (st != SIU_OK) return st;
    }
    for (size_t i = 0; i < b->len; i++) {
        Status st = push_retained(c, out, &b->items[i]);
        if (st != SIU_OK) return st;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_reverse(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = l->len; i-- > 0; ) {
        Status st = push_retained(c, out, &l->items[i]);
        if (st != SIU_OK) return st;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 61 sort：稳定归并；元素必须全 int / 全 float / 全 str                */
/* ------------------------------------------------------------------ */
static int cmp_plain(const Value *a, const Value *b, int type) {
    if (type == V_INT) {
        if (a->as.i < b->as.i) return -1;
        if (a->as.i > b->as.i) return 1;
        return 0;
    }
    if (type == V_FLOAT) {
        double d = a->as.f - b->as.f;
        return d < 0 ? -1 : (d > 0 ? 1 : 0);
    }
    return strcmp(a->as.s->data, b->as.s->data);
}

/* 自底向上稳定归并；cmp<=0 表示左侧优先（稳定） */
static void merge_sort_plain(Value *a, Value *tmp, size_t n, int type) {
    for (size_t width = 1; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * width) {
            size_t mid = lo + width < n ? lo + width : n;
            size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (cmp_plain(&a[i], &a[j], type) <= 0) tmp[k++] = a[i++];
                else tmp[k++] = a[j++];
            }
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
        }
        if (n > 0) memcpy(a, tmp, n * sizeof(Value));
    }
}

static Status fn_sort(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;

    VType type = V_NIL;
    bool have = false;
    for (size_t i = 0; i < l->len; i++) {
        VType t = l->items[i].type;
        if (t != V_INT && t != V_FLOAT && t != V_STR) {
            return nat_raise(c, SIU_E0515,
                             "list.sort 的第 %d 个元素类型是 %s，只能全为 int/float/str",
                             (int)i, vtype_name(t));
        }
        if (!have) { type = t; have = true; }
        else if (t != type) {
            return nat_raise(c, SIU_E0515,
                             "list.sort 的第 %d 个元素是 %s，与前面的 %s 不一致",
                             (int)i, vtype_name(t), vtype_name(type));
        }
    }

    size_t n = l->len;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    if (n == 0) {
        nat_return(c, v_list(out));
        return SIU_OK;
    }
    Value *arr = (Value *)siu_malloc(n * sizeof(Value));
    Value *tmp = (Value *)siu_malloc(n * sizeof(Value));
    if (!arr || !tmp) {
        siu_free(arr);
        siu_free(tmp);
        list_release(out);
        return nat_raise(c, SIU_E9000, "分配排序缓冲失败");
    }
    for (size_t i = 0; i < n; i++) {
        arr[i] = l->items[i];
        value_retain(arr[i]);
    }
    merge_sort_plain(arr, tmp, n, type);
    siu_free(tmp);
    for (size_t i = 0; i < n; i++) {
        if (!list_push(out, arr[i])) { /* 移交 retain */
            for (size_t j = i; j < n; j++) value_release(arr[j]);
            siu_free(arr);
            list_release(out);
            return nat_raise(c, SIU_E9000, "列表扩容失败");
        }
    }
    siu_free(arr);
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 62 sort_by：比较函数 fn(a,b) -> int|float，稳定                     */
/* ------------------------------------------------------------------ */
struct SortCtx {
    NativeCall *c;
    Closure    *cl;
    int         fatal;
};

static int cmp_by_cb(struct SortCtx *ctx, const Value *a, const Value *b) {
    NativeCall *c = ctx->c;
    Value argv[2];
    argv[0] = *a; value_retain(argv[0]);
    argv[1] = *b; value_retain(argv[1]);
    Value out;
    Status st = invoke_cb(c, ctx->cl, 2, argv, &out);
    if (st != SIU_OK) { ctx->fatal = 1; return 0; }
    int r;
    if (out.type == V_INT) {
        r = out.as.i < 0 ? -1 : (out.as.i > 0 ? 1 : 0);
    } else if (out.type == V_FLOAT) {
        r = out.as.f < 0 ? -1 : (out.as.f > 0 ? 1 : 0);
    } else {
        value_release(out);
        (void)nat_raise(c, SIU_E0515,
                        "list.sort_by 的比较函数必须返回 int/float，实际是 %s",
                        vtype_name(out.type));
        ctx->fatal = 1;
        return 0;
    }
    value_release(out);
    return r;
}

static void merge_sort_by(struct SortCtx *ctx, Value *a, Value *tmp, size_t n) {
    for (size_t width = 1; width < n && !ctx->fatal; width *= 2) {
        for (size_t lo = 0; lo < n && !ctx->fatal; lo += 2 * width) {
            size_t mid = lo + width < n ? lo + width : n;
            size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi && !ctx->fatal) {
                int r = cmp_by_cb(ctx, &a[i], &a[j]);
                if (r <= 0) tmp[k++] = a[i++];
                else tmp[k++] = a[j++];
            }
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
        }
        if (!ctx->fatal && n > 0) memcpy(a, tmp, n * sizeof(Value));
    }
}

static Status fn_sort_by(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;

    size_t n = l->len;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    if (n == 0) {
        nat_return(c, v_list(out));
        return SIU_OK;
    }
    Value *arr = (Value *)siu_malloc(n * sizeof(Value));
    Value *tmp = (Value *)siu_malloc(n * sizeof(Value));
    if (!arr || !tmp) {
        siu_free(arr);
        siu_free(tmp);
        list_release(out);
        return nat_raise(c, SIU_E9000, "分配排序缓冲失败");
    }
    for (size_t i = 0; i < n; i++) {
        arr[i] = l->items[i];
        value_retain(arr[i]);
    }
    struct SortCtx ctx = { c, cl, 0 };
    merge_sort_by(&ctx, arr, tmp, n);
    siu_free(tmp);
    if (ctx.fatal) {
        for (size_t i = 0; i < n; i++) value_release(arr[i]);
        siu_free(arr);
        list_release(out);
        return SIU_ERR; /* vm 已有诊断 */
    }
    for (size_t i = 0; i < n; i++) {
        if (!list_push(out, arr[i])) {
            for (size_t j = i; j < n; j++) value_release(arr[j]);
            siu_free(arr);
            list_release(out);
            return nat_raise(c, SIU_E9000, "列表扩容失败");
        }
    }
    siu_free(arr);
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 63 map / 64 filter / 66 each / 67 any / 68 all                      */
/* ------------------------------------------------------------------ */
static Status fn_map(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;

    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < l->len; i++) {
        Value argv[2];
        int argc = cb_prepare_args(cl, &l->items[i], i, argv);
        Value mapped;
        Status st = invoke_cb(c, cl, argc, argv, &mapped);
        if (st != SIU_OK) { list_release(out); return st; }
        if (!list_push(out, mapped)) { /* 接管 mapped */
            value_release(mapped);
            list_release(out);
            return nat_raise(c, SIU_E9000, "列表扩容失败");
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_filter(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;

    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < l->len; i++) {
        Value argv[2];
        int argc = cb_prepare_args(cl, &l->items[i], i, argv);
        Value pred;
        Status st = invoke_cb(c, cl, argc, argv, &pred);
        if (st != SIU_OK) { list_release(out); return st; }
        if (pred.type != V_BOOL) {
            value_release(pred);
            list_release(out);
            return nat_raise(c, SIU_E0510,
                             "filter 的谓词必须返回 bool，实际是 %s",
                             vtype_name(pred.type));
        }
        bool keep = pred.as.b;
        value_release(pred);
        if (keep) {
            Status ps = push_retained(c, out, &l->items[i]);
            if (ps != SIU_OK) return ps;
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_each(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;
    for (size_t i = 0; i < l->len; i++) {
        Value argv[2];
        int argc = cb_prepare_args(cl, &l->items[i], i, argv);
        Value ignored;
        Status st = invoke_cb(c, cl, argc, argv, &ignored);
        if (st != SIU_OK) return st;
        value_release(ignored);
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_any(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;
    for (size_t i = 0; i < l->len; i++) {
        Value argv[2];
        int argc = cb_prepare_args(cl, &l->items[i], i, argv);
        Value pred;
        Status st = invoke_cb(c, cl, argc, argv, &pred);
        if (st != SIU_OK) return st;
        if (pred.type != V_BOOL) {
            value_release(pred);
            return nat_raise(c, SIU_E0510,
                             "any 的谓词必须返回 bool，实际是 %s",
                             vtype_name(pred.type));
        }
        bool r = pred.as.b;
        value_release(pred);
        if (r) { nat_return(c, v_bool(true)); return SIU_OK; }
    }
    nat_return(c, v_bool(false));
    return SIU_OK;
}

static Status fn_all(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;
    for (size_t i = 0; i < l->len; i++) {
        Value argv[2];
        int argc = cb_prepare_args(cl, &l->items[i], i, argv);
        Value pred;
        Status st = invoke_cb(c, cl, argc, argv, &pred);
        if (st != SIU_OK) return st;
        if (pred.type != V_BOOL) {
            value_release(pred);
            return nat_raise(c, SIU_E0510,
                             "all 的谓词必须返回 bool，实际是 %s",
                             vtype_name(pred.type));
        }
        bool r = pred.as.b;
        value_release(pred);
        if (!r) { nat_return(c, v_bool(false)); return SIU_OK; }
    }
    nat_return(c, v_bool(true));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 65 reduce(list, fn, init?) -> value                                 */
/* ------------------------------------------------------------------ */
static Status fn_reduce(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    List *l;
    Closure *cl;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    if (nat_get_fn(c, 1, &cl) != SIU_OK) return SIU_ERR;

    Value acc;
    size_t i = 0;
    if (c->argc >= 3) {
        acc = c->argv[2];
        value_retain(acc);
    } else {
        if (l->len == 0) {
            return nat_raise(c, SIU_E0515,
                             "list.reduce 对空列表必须提供初始值");
        }
        acc = l->items[0];
        value_retain(acc);
        i = 1;
    }
    for (; i < l->len; i++) {
        Value argv[2];
        argv[0] = acc; value_retain(argv[0]);
        argv[1] = l->items[i]; value_retain(argv[1]);
        Value out;
        Status st = invoke_cb(c, cl, 2, argv, &out);
        value_release(acc); /* 旧 acc 不再需要 */
        if (st != SIU_OK) return st;
        acc = out; /* 接管 */
    }
    nat_return(c, acc);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 69 unique（保序深比较去重）/ 70 flatten（只展开一层）                 */
/* ------------------------------------------------------------------ */
static Status fn_unique(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < l->len; i++) {
        bool dup = false;
        for (size_t j = 0; j < out->len; j++) {
            if (value_equal(&l->items[i], &out->items[j])) { dup = true; break; }
        }
        if (dup) continue;
        Status st = push_retained(c, out, &l->items[i]);
        if (st != SIU_OK) return st;
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_flatten(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "分配列表失败");
    for (size_t i = 0; i < l->len; i++) {
        const Value *e = &l->items[i];
        if (e->type == V_LIST) {
            for (size_t k = 0; k < e->as.l->len; k++) {
                Status st = push_retained(c, out, &e->as.l->items[k]);
                if (st != SIU_OK) return st;
            }
        } else {
            Status st = push_retained(c, out, e);
            if (st != SIU_OK) return st;
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 注册表                                                               */
/* ------------------------------------------------------------------ */
static const NativeEntry entries[] = {
    {"list", "push",      fn_push,      2, 2, false, "push(list, v) -> int",                "int",    "raise:SIU-E0515", true,  51},
    {"list", "pop",       fn_pop,       1, 1, false, "pop(list) -> value",                  "value",  "raise:SIU-E0503", true,  52},
    {"list", "insert",    fn_insert,    3, 3, false, "insert(list, index, v) -> nil",       "nil",    "raise:SIU-E0503", true,  53},
    {"list", "remove_at", fn_remove_at, 2, 2, false, "remove_at(list, index) -> value",     "value",  "raise:SIU-E0503", true,  54},
    {"list", "clear",     fn_clear,     1, 1, false, "clear(list) -> nil",                  "nil",    "raise:SIU-E0515", true,  55},
    {"list", "index_of",  fn_index_of,  2, 2, false, "index_of(list, v) -> int",            "int",    "raise:SIU-E0515", false, 56},
    {"list", "contains",  fn_contains,  2, 2, false, "contains(list, v) -> bool",           "bool",   "raise:SIU-E0515", false, 57},
    {"list", "slice",     fn_slice,     2, 3, false, "slice(list, start, end?) -> list",    "list",   "raise:SIU-E0515", false, 58},
    {"list", "concat",    fn_concat,    2, 2, false, "concat(a, b) -> list",                "list",   "raise:SIU-E0515", false, 59},
    {"list", "reverse",   fn_reverse,   1, 1, false, "reverse(list) -> list",               "list",   "raise:SIU-E0515", false, 60},
    {"list", "sort",      fn_sort,      1, 1, false, "sort(list) -> list",                  "list",   "raise:SIU-E0515", false, 61},
    {"list", "sort_by",   fn_sort_by,   2, 2, false, "sort_by(list, fn) -> list",           "list",   "raise:SIU-E0515", false, 62},
    {"list", "map",       fn_map,       2, 2, false, "map(list, fn) -> list",               "list",   "raise:SIU-E0515", false, 63},
    {"list", "filter",    fn_filter,    2, 2, false, "filter(list, fn) -> list",            "list",   "raise:SIU-E0510", false, 64},
    {"list", "reduce",    fn_reduce,    2, 3, false, "reduce(list, fn, init?) -> value",    "value",  "raise:SIU-E0515", false, 65},
    {"list", "each",      fn_each,      2, 2, false, "each(list, fn) -> nil",               "nil",    "raise:SIU-E0515", false, 66},
    {"list", "any",       fn_any,       2, 2, false, "any(list, fn) -> bool",               "bool",   "raise:SIU-E0510", false, 67},
    {"list", "all",       fn_all,       2, 2, false, "all(list, fn) -> bool",               "bool",   "raise:SIU-E0510", false, 68},
    {"list", "unique",    fn_unique,    1, 1, false, "unique(list) -> list",                "list",   "raise:SIU-E0515", false, 69},
    {"list", "flatten",   fn_flatten,   1, 1, false, "flatten(list) -> list",               "list",   "raise:SIU-E0515", false, 70},
};

size_t mod_list_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof(entries) / sizeof(entries[0]);
}
