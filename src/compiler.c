/* Siu compiler: module graph -> bytecode Program (docs/05 sections 1-3, section 8)
 *
 * - One Proto is produced per module top level and per function/anonymous function
 * - Strictly generated according to the 48 instructions and stack effects; the
 *   constant pool is deduplicated by value; the Span table is shared and
 *   deduplicated across the whole program
 * - max_stack is modeled with an abstract stack (conservative)
 * - Lightweight static type tracking: illegal binary operations where both sides
 *   are known are reported early as E0501 (the runtime still has a fallback)
 * - A Program is never produced when there are error-level diagnostics
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "common.h"
#include "ast.h"
#include "diag.h"
#include "compiler.h"
#include "resolver.h"
#include "bytecode.h"
#include "errors.h"
#include "value.h"
#include "lexer.h"

#define MAX_LOCALS_LIMIT 65535
#define MAX_CONST_LIMIT  1048576
#define MAX_CODE_LIMIT   1048575

/* ---- Lightweight static type labels ---- */
typedef enum {
    T_UNKNOWN = 0,
    T_NIL, T_BOOL, T_INT, T_FLOAT, T_STR, T_LIST, T_MAP, T_FN
} STy;

/* Frame stack depth limit: the parser nesting limit is 256, plus the module
 * root frame and slack. Must be >= the parser's SIU_MAX_PARSE_DEPTH, otherwise
 * deeply nested fns will write out of bounds in frames[]. */
#define CX_MAX_FRAMES 320

typedef struct EFrame {
    int     proto_idx;   /* protos[] index; never cache Proto* -- protos may realloc */
    Insn   *code;
    int     ncode, capcode;
    int     stack, maxstack;
    STy    *slotty;
    int     slottycap;
    int     loopdepth;   /* Number of nested loops currently being compiled within this frame (this frame only) */
    int     constcap;
    /* Constant deduplication hash (Value -> const index within this proto).
     * Slots store const_index+1; 0 means empty. Open addressing with linear probing. */
    int    *ctab;
    size_t  cslots;      /* Power of two */
    size_t  cused;
} EFrame;

typedef struct Cx {
    Program     *prog;
    DiagList    *diags;
    EFrame       frames[CX_MAX_FRAMES];
    int          nframe;
    int          spancap;
    int          protocap;
    int          modcap;
    int         *brk;  int nbrk, capbrk;
    int         *cont; int ncont, capcont;
    Span         last_span;
    /* Span deduplication hash (whole-program Span -> spans index). Slots store idx+1; 0 means empty. */
    int         *spantab;
    size_t       spanslots;
    size_t       spanused;
} Cx;

/* ================= Basic utilities ================= */

static EFrame *fr(Cx *cx) { return &cx->frames[cx->nframe - 1]; }

/* Always fetch Proto through its index: p->protos reallocs inside proto_new,
 * and caching Proto* becomes use-after-realloc in an outer frame (heap corruption). */
static Proto *fr_proto(Cx *cx) { return &cx->prog->protos[fr(cx)->proto_idx]; }

static const char *sty_name(STy t)
{
    switch (t) {
    case T_NIL: return "nil";
    case T_BOOL: return "bool";
    case T_INT: return "int";
    case T_FLOAT: return "float";
    case T_STR: return "str";
    case T_LIST: return "list";
    case T_MAP: return "map";
    case T_FN: return "fn";
    default: return "?";
    }
}

static bool ty_num(STy t) { return t == T_INT || t == T_FLOAT; }

static const char *op_text(TokenKind op)
{
    switch (op) {
    case TK_PLUS: return "+";
    case TK_MINUS: return "-";
    case TK_STAR: return "*";
    case TK_SLASH: return "/";
    case TK_PERCENT: return "%";
    case TK_DOTDOT: return "..";
    case TK_EQ: return "==";
    case TK_NE: return "!=";
    case TK_LT: return "<";
    case TK_LE: return "<=";
    case TK_GT: return ">";
    case TK_GE: return ">=";
    case TK_AND: return "and";
    case TK_OR: return "or";
    case TK_BANG: return "not";
    case TK_BITAND: return "&";
    case TK_BITOR: return "|";
    case TK_BXOR: return "^";
    case TK_BNOT: return "~";
    case TK_SHL: return "<<";
    case TK_SHR: return ">>";
    default: return "?";
    }
}

static void oom_diag(DiagList *dl)
{
    Diagnostic *d = dl_add(dl, SEV_ERROR, PH_INTERNAL, SIU_E9000, "Out of memory");
    if (d) diag_note(d, "This is a defect in Siu, not a problem in your code");
}

/* ---------------- Span table ---------------- */
static uint64_t mix64(uint64_t h)
{
    h ^= h >> 33; h *= UINT64_C(0xFF51AFD7ED558CCD);
    h ^= h >> 33; h *= UINT64_C(0xC4CEB9FE1A85EC53);
    h ^= h >> 33;
    return h;
}

static uint64_t span_hash(Span s)
{
    uint64_t h = (uint64_t)(uintptr_t)s.file;
    h ^= mix64((uint64_t)(uint32_t)s.line   + (UINT64_C(0x9E3779B9) << 1));
    h ^= mix64((uint64_t)(uint32_t)s.col    + UINT64_C(0x517CC1B727220A95));
    h ^= mix64((uint64_t)(uint32_t)s.end_line);
    h ^= mix64((uint64_t)(uint32_t)s.end_col);
    return mix64(h);
}

static bool span_eq(Span a, Span b)
{
    return a.file == b.file && a.line == b.line && a.col == b.col &&
           a.end_line == b.end_line && a.end_col == b.end_col;
}

static int span_idx(Cx *cx, Span sp)
{
    if (!span_valid(sp)) sp = cx->last_span;
    if (span_valid(sp)) cx->last_span = sp;
    Program *p = cx->prog;

    /* First time: build the table (capacity 16) */
    if (!cx->spantab) {
        cx->spanslots = 16;
        cx->spantab = (int *)siu_calloc(cx->spanslots, sizeof(int));
        if (!cx->spantab) { oom_diag(cx->diags); return 0; }
    }

    size_t mask = cx->spanslots - 1;
    size_t h = (size_t)(span_hash(sp) & mask);
    for (;;) {
        int slot = cx->spantab[h];
        if (slot == 0) break;                 /* Empty slot: miss */
        if (span_eq(p->spans[slot - 1], sp)) return slot - 1;
        h = (h + 1) & mask;
    }

    /* Miss: append to the spans table */
    if (p->nspans >= cx->spancap) {
        int nc = cx->spancap ? cx->spancap * 2 : 16;
        Span *ns = siu_realloc(p->spans, sizeof(Span) * (size_t)nc);
        if (!ns) { oom_diag(cx->diags); return 0; }
        p->spans = ns; cx->spancap = nc;
    }
    int idx = p->nspans++;
    p->spans[idx] = sp;
    cx->spantab[h] = idx + 1;
    cx->spanused++;

    /* Grow and rebuild at load factor ~0.7 */
    if (cx->spanused * 10 >= cx->spanslots * 7) {
        size_t ns = cx->spanslots * 2;
        int *nt = (int *)siu_calloc(ns, sizeof(int));
        if (nt) {
            size_t nm = ns - 1;
            for (int i = 0; i < (int)cx->spanslots; i++) {
                int s = cx->spantab[i];
                if (s == 0) continue;
                size_t hh = (size_t)(span_hash(p->spans[s - 1]) & nm);
                while (nt[hh] != 0) hh = (hh + 1) & nm;
                nt[hh] = s;
            }
            siu_free(cx->spantab);
            cx->spantab = nt;
            cx->spanslots = ns;
        }
    }
    return idx;
}

/* ---------------- Constant pool ---------------- */
static bool const_eq(Value a, Value b)
{
    if (a.type != b.type) return false;
    switch (a.type) {
    case V_NIL: return true;
    case V_BOOL: return a.as.b == b.as.b;
    case V_INT: return a.as.i == b.as.i;
    case V_FLOAT: {
        union { double f; uint64_t u; } x, y;
        x.f = a.as.f; y.f = b.as.f;
        return x.u == y.u;
    }
    case V_STR:
        return a.as.s->len_bytes == b.as.s->len_bytes &&
               memcmp(a.as.s->data, b.as.s->data, a.as.s->len_bytes) == 0;
    default: return false;
    }
}

static uint64_t value_hash(Value v)
{
    uint64_t h = (uint64_t)v.type;
    switch (v.type) {
    case V_NIL: break;
    case V_BOOL: h ^= v.as.b ? 0x9E3779B9u : 0; break;
    case V_INT:  h ^= mix64((uint64_t)v.as.i); break;
    case V_FLOAT: {
        union { double f; uint64_t u; } x; x.f = v.as.f;
        h ^= mix64(x.u);
        break;
    }
    case V_STR: {
        const unsigned char *d = (const unsigned char *)(v.as.s ? v.as.s->data : "");
        size_t n = v.as.s ? v.as.s->len_bytes : 0;
        for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= UINT64_C(1099511628211); }
        break;
    }
    default: break;
    }
    return mix64(h);
}

static int add_const(Cx *cx, Value v)
{
    Proto *pr = fr_proto(cx);
    EFrame *f = fr(cx);

    /* First time: build the table (capacity 16) */
    if (!f->ctab) {
        f->cslots = 16;
        f->ctab = (int *)siu_calloc(f->cslots, sizeof(int));
        if (!f->ctab) { oom_diag(cx->diags); return 0; }
    }

    size_t mask = f->cslots - 1;
    uint64_t hv = value_hash(v);
    size_t h = (size_t)(hv & mask);
    for (;;) {
        int slot = f->ctab[h];
        if (slot == 0) break;
        if (const_eq(pr->consts[slot - 1], v)) return slot - 1;
        h = (h + 1) & mask;
    }

    if (pr->nconsts >= MAX_CONST_LIMIT) {
        dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E0402,
               "Too many constants (%d, limit %d)", pr->nconsts + 1, MAX_CONST_LIMIT);
        return 0;
    }
    if (pr->nconsts >= f->constcap) {
        int nc = f->constcap ? f->constcap * 2 : 8;
        Value *nv = siu_realloc(pr->consts, sizeof(Value) * (size_t)nc);
        if (!nv) { oom_diag(cx->diags); return 0; }
        pr->consts = nv;
        f->constcap = nc;
    }
    int idx = pr->nconsts++;
    pr->consts[idx] = v;
    f->ctab[h] = idx + 1;
    f->cused++;

    /* Grow and rebuild at load factor ~0.7 */
    if (f->cused * 10 >= f->cslots * 7) {
        size_t ns = f->cslots * 2;
        int *nt = (int *)siu_calloc(ns, sizeof(int));
        if (nt) {
            size_t nm = ns - 1;
            for (int i = 0; i < (int)f->cslots; i++) {
                int s = f->ctab[i];
                if (s == 0) continue;
                size_t hh = (size_t)(value_hash(pr->consts[s - 1]) & nm);
                while (nt[hh] != 0) hh = (hh + 1) & nm;
                nt[hh] = s;
            }
            siu_free(f->ctab);
            f->ctab = nt;
            f->cslots = ns;
        }
    }
    return idx;
}

/* ---------------- Instruction emission and stack effects ---------------- */
static void stack_delta(EFrame *f, int d)
{
    f->stack += d;
    if (f->stack > f->maxstack) f->maxstack = f->stack;
}

static int emit(Cx *cx, int op, int operand, Span sp)
{
    EFrame *f = fr(cx);
    if (f->ncode >= f->capcode) {
        int nc = f->capcode ? f->capcode * 2 : 16;
        Insn *ni = siu_realloc(f->code, sizeof(Insn) * (size_t)nc);
        if (!ni) { oom_diag(cx->diags); return f->ncode; }
        f->code = ni; f->capcode = nc;
    }
    if (f->ncode >= MAX_CODE_LIMIT) {
        dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E0403,
               "Function \"%s\" has too many instructions (limit %d)", fr_proto(cx)->name, MAX_CODE_LIMIT);
        return f->ncode;
    }
    Insn in;
    in.op = op;
    in.operand = operand;
    in.span = span_idx(cx, sp);
    f->code[f->ncode++] = in;

    switch (op) {
    case OP_CONST: case OP_LOAD_LOCAL: case OP_LOAD_UPVAL: case OP_LOAD_BUILTIN:
    case OP_MAKE_CLOSURE: case OP_IMPORT:
        stack_delta(f, +1); break;
    case OP_STORE_LOCAL: case OP_STORE_UPVAL: case OP_POP:
        stack_delta(f, -1); break;
    case OP_MAKE_LIST:
        stack_delta(f, 1 - operand); break;
    case OP_MAKE_MAP:
        stack_delta(f, 1 - 2 * operand); break;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
    case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
    case OP_CONCAT: case OP_NEG: case OP_NOT:
    case OP_GET_FIELD: case OP_GET_INDEX: case OP_ITER_NEW:
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_BNOT:
    case OP_SHL: case OP_SHR:
        break;
    case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
        stack_delta(f, -1); break;
    case OP_CALL:
        stack_delta(f, -operand); break;
    case OP_RETURN:
        stack_delta(f, -1); break;
    case OP_SET_INDEX:
        stack_delta(f, -3); break;
    case OP_SET_FIELD:
        stack_delta(f, -2); break;
    case OP_ITER_NEXT:
        stack_delta(f, +1); break;
    case OP_DUP:
        stack_delta(f, +1); break;
    case OP_HALT: case OP_RETURN_NIL: case OP_JUMP: case OP_CHECK_BOOL: case OP_NOP:
    default:
        break;
    }
    return f->ncode - 1;
}

static void patch_jump(Cx *cx, int insn_idx, int target)
{
    EFrame *f = fr(cx);
    if (insn_idx < 0 || insn_idx >= f->ncode) return;
    int off = target - (insn_idx + 1);
    if (off < -MAX_CODE_LIMIT || off > MAX_CODE_LIMIT)
        dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E0403,
               "Jump offset too large (%d instructions, limit %d)", off, MAX_CODE_LIMIT);
    f->code[insn_idx].operand = off;
}

/* ---------------- Proto construction ---------------- */
static Proto *proto_new(Cx *cx, const char *name, FnScopeInfo *fi)
{
    Program *p = cx->prog;
    if (p->nprotos >= cx->protocap) {
        int nc = cx->protocap ? cx->protocap * 2 : 8;
        Proto *np = siu_realloc(p->protos, sizeof(Proto) * (size_t)nc);
        if (!np) { oom_diag(cx->diags); return NULL; }
        p->protos = np; cx->protocap = nc;
    }
    Proto *pr = &p->protos[p->nprotos++];
    memset(pr, 0, sizeof *pr);
    pr->name = siu_strdup(name);
    pr->arity = fi ? fi->nparams : 0;
    pr->nparams = pr->arity;
    pr->nlocals = fi ? fi->nlocals : 0;
    if (fi && fi->nlocals > 0) {
        pr->boxed = siu_calloc(1, (size_t)fi->nlocals);
        if (pr->boxed && fi->boxed)
            memcpy(pr->boxed, fi->boxed, (size_t)fi->nlocals);
    }
    if (fi && fi->nupvals > 0) {
        pr->upvals = siu_malloc(sizeof(UpvalDesc) * (size_t)fi->nupvals);
        if (pr->upvals) {
            for (int i = 0; i < fi->nupvals; i++) {
                pr->upvals[i].from_local = fi->upvals[i].from_local;
                pr->upvals[i].index = fi->upvals[i].index;
            }
            pr->nupvals = fi->nupvals;
        }
    }
    if (pr->nlocals > MAX_LOCALS_LIMIT)
        dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E0401,
               "Function \"%s\" has too many local variables (%d, limit %d)",
               pr->name, pr->nlocals, MAX_LOCALS_LIMIT);
    return pr;
}

static void push_frame(Cx *cx, int proto_idx)
{
    if (cx->nframe >= CX_MAX_FRAMES) {
        dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E9000,
               "Compilation frame stack too deep (%d levels, limit %d)", cx->nframe + 1, CX_MAX_FRAMES);
        return;
    }
    Proto *pr = &cx->prog->protos[proto_idx];
    EFrame *f = &cx->frames[cx->nframe++];
    memset(f, 0, sizeof *f);
    f->proto_idx = proto_idx;
    f->slottycap = pr->nlocals > 0 ? pr->nlocals : 4;
    f->slotty = siu_calloc((size_t)(f->slottycap > 0 ? f->slottycap : 1), sizeof(STy));
}

static void pop_frame(Cx *cx)
{
    EFrame *f = fr(cx);
    Proto *pr = fr_proto(cx);
    pr->code = f->code;
    pr->ncode = f->ncode;
    pr->max_stack = f->maxstack;
    siu_free(f->slotty);
    siu_free(f->ctab);
    f->ctab = NULL; f->cslots = 0; f->cused = 0;
    cx->nframe--;
}

static void set_ty(Cx *cx, int slot, STy t)
{
    EFrame *f = fr(cx);
    if (slot < 0) return;
    if (slot >= f->slottycap) {
        int nc = f->slottycap * 2;
        while (nc <= slot) nc *= 2;
        STy *ns = siu_realloc(f->slotty, sizeof(STy) * (size_t)nc);
        if (!ns) return;
        memset(ns + f->slottycap, 0, sizeof(STy) * (size_t)(nc - f->slottycap));
        f->slotty = ns; f->slottycap = nc;
    }
    f->slotty[slot] = t;
}

static STy get_ty(Cx *cx, int slot)
{
    EFrame *f = fr(cx);
    if (slot < 0 || slot >= f->slottycap) return T_UNKNOWN;
    return f->slotty[slot];
}

/* ---------------- Type checking ---------------- */
static void diag_type_err(Cx *cx, TokenKind op, STy ta, Span spa, STy tb, Span spb)
{
    Diagnostic *d = dl_add(cx->diags, SEV_ERROR, PH_COMPILE, SIU_E0501,
                           "Operator \"%s\" does not support %s and %s",
                           op_text(op), sty_name(ta), sty_name(tb));
    if (!d) return;
    if (span_valid(spa)) diag_primary(d, spa, NULL);
    if (span_valid(spb)) diag_secondary(d, spb, NULL);
    if (op == TK_PLUS && ((ta == T_INT || ta == T_FLOAT) && tb == T_STR))
        diag_help(d, "Convert the number to a string with str(value) .. string before concatenating");
    else if (op == TK_PLUS && (ta == T_STR && (tb == T_INT || tb == T_FLOAT)))
        diag_help(d, "Convert the number to a string with string .. str(value) before concatenating");
    else if (op == TK_DOTDOT)
        diag_help(d, "Both sides of .. must be str; convert numbers with str() first");
    else
        diag_help(d, "Unify the types on both sides before operating");
}

static STy check_arith(Cx *cx, TokenKind op, STy ta, Span spa, STy tb, Span spb)
{
    bool known = (ta != T_UNKNOWN && tb != T_UNKNOWN);
    switch (op) {
    case TK_PLUS: case TK_MINUS: case TK_STAR: case TK_PERCENT:
        if (known) {
            if (!ty_num(ta) || !ty_num(tb) || ta != tb) {
                diag_type_err(cx, op, ta, spa, tb, spb);
                return T_UNKNOWN;
            }
            return ta;
        }
        return (ta == T_FLOAT || tb == T_FLOAT) ? T_FLOAT : T_INT;
    case TK_SLASH:
        if (known && (!ty_num(ta) || !ty_num(tb)))
            diag_type_err(cx, op, ta, spa, tb, spb);
        return T_FLOAT;
    case TK_DOTDOT:
        if (known && (ta != T_STR || tb != T_STR))
            diag_type_err(cx, op, ta, spa, tb, spb);
        return T_STR;
    case TK_EQ: case TK_NE:
        return T_BOOL;
    case TK_LT: case TK_LE: case TK_GT: case TK_GE:
        if (known) {
            bool ok = (ty_num(ta) && ty_num(tb)) || (ta == T_STR && tb == T_STR);
            if (!ok) diag_type_err(cx, op, ta, spa, tb, spb);
        }
        return T_BOOL;
    case TK_BITAND: case TK_BITOR: case TK_BXOR:
    case TK_SHL: case TK_SHR:
        /* Bitwise operations (docs/02 section 3.6): the VM performs the int check
         * (E0501) and shift-amount range check (E0520) at runtime. We do not report
         * compile-time E0501 early here, so that `1.5 & 1` goes through the runtime
         * diagnostic (exit 70) instead of a compile-time one (exit 65); the result
         * is always int. */
        (void)known; (void)ta; (void)tb; (void)spa; (void)spb;
        return T_INT;
    default:
        return T_UNKNOWN;
    }
}

static bool __attribute__((unused)) lit_is_zero(Node *e)
{
    if (!e || e->kind != N_LITERAL) return false;
    if (e->lit.type == V_INT) return e->lit.as.i == 0;
    if (e->lit.type == V_FLOAT) return e->lit.as.f == 0.0;
    return false;
}

/* ---------------- Forward declarations ---------------- */
static STy c_expr(Cx *cx, Node *e);
static void c_stmt(Cx *cx, Node *s);
static int compile_function(Cx *cx, Node *fnn);

static STy builtin_ret_type(const char *name)
{
    if (strcmp(name, "len") == 0) return T_INT;
    if (strcmp(name, "str") == 0) return T_STR;
    if (strcmp(name, "type") == 0) return T_STR;
    if (strcmp(name, "int") == 0) return T_INT;
    if (strcmp(name, "float") == 0) return T_FLOAT;
    if (strcmp(name, "range") == 0) return T_LIST;
    return T_UNKNOWN;
}

/* ---------------- Expressions ---------------- */
static STy c_expr(Cx *cx, Node *e)
{
    EFrame *f = fr(cx);
    if (!e) return T_UNKNOWN;
    switch (e->kind) {
    case N_LITERAL: {
        Value v = e->lit;
        int k = add_const(cx, v);
        emit(cx, OP_CONST, k, e->span);
        switch (v.type) {
        case V_NIL: return T_NIL;
        case V_BOOL: return T_BOOL;
        case V_INT: return T_INT;
        case V_FLOAT: return T_FLOAT;
        case V_STR: return T_STR;
        default: return T_UNKNOWN;
        }
    }
    case N_IDENT:
        switch (e->sym_kind) {
        case SYM_LOCAL:
            emit(cx, OP_LOAD_LOCAL, e->sym_index, e->span);
            return get_ty(cx, e->sym_index);
        case SYM_UPVAL:
            emit(cx, OP_LOAD_UPVAL, e->sym_index, e->span);
            return T_UNKNOWN;
        case SYM_BUILTIN:
            emit(cx, OP_LOAD_BUILTIN, e->sym_index, e->span);
            return builtin_ret_type(e->name);
        default:
            return T_UNKNOWN;
        }
    case N_BINARY: {
        TokenKind op = e->op;
        if (op == TK_AND || op == TK_OR) {
            STy ta = c_expr(cx, e->a);
            emit(cx, OP_CHECK_BOOL, -1, e->a->span);
            int jshort = emit(cx, op == TK_AND ? OP_JUMP_IF_FALSE : OP_JUMP_IF_TRUE,
                              -1, e->a->span);
            STy tb = c_expr(cx, e->b);
            emit(cx, OP_CHECK_BOOL, -1, e->b ? e->b->span : e->span);
            int merge_depth = f->stack;  /* Stack depth after the two branches merge = one bool result */
            if (ta != T_UNKNOWN && ta != T_BOOL)
                diag_type_err(cx, op, ta, e->a->span, T_BOOL, e->a->span);
            if (tb != T_UNKNOWN && tb != T_BOOL && e->b)
                diag_type_err(cx, op, T_BOOL, e->b->span, tb, e->b->span);
            int jend = emit(cx, OP_JUMP, -1, e->span);
            patch_jump(cx, jshort, f->ncode);
            emit(cx, OP_CONST, add_const(cx, v_bool(op == TK_OR)), e->span);
            patch_jump(cx, jend, f->ncode);
            /* This CONST above only executes in the short-circuit branch; linear
             * stack tracking overestimates by one level. Return to the merge depth
             * here so max_stack does not drift without bound with the number of
             * and/or nodes. */
            f->stack = merge_depth;
            return T_BOOL;
        }
        STy ta = c_expr(cx, e->a);
        STy tb = c_expr(cx, e->b);
        STy res = check_arith(cx, op, ta, e->a->span, tb, e->b ? e->b->span : e->span);
        /* D4 decision: division by zero is not reported as E0502 at compile time
         * (that would pair runtime code with a compile-section exit=65). Leave
         * E0502 to the VM at runtime -> exit=70, consistent with docs/03 section 3.5. */
        switch (op) {
        case TK_PLUS: emit(cx, OP_ADD, -1, e->span); break;
        case TK_MINUS: emit(cx, OP_SUB, -1, e->span); break;
        case TK_STAR: emit(cx, OP_MUL, -1, e->span); break;
        case TK_SLASH: emit(cx, OP_DIV, -1, e->span); break;
        case TK_PERCENT: emit(cx, OP_MOD, -1, e->span); break;
        case TK_EQ: emit(cx, OP_EQ, -1, e->span); break;
        case TK_NE: emit(cx, OP_NE, -1, e->span); break;
        case TK_LT: emit(cx, OP_LT, -1, e->span); break;
        case TK_LE: emit(cx, OP_LE, -1, e->span); break;
        case TK_GT: emit(cx, OP_GT, -1, e->span); break;
        case TK_GE: emit(cx, OP_GE, -1, e->span); break;
        case TK_DOTDOT: emit(cx, OP_CONCAT, -1, e->span); break;
        case TK_BITAND: emit(cx, OP_BAND, -1, e->span); break;
        case TK_BITOR:  emit(cx, OP_BOR, -1, e->span); break;
        case TK_BXOR:   emit(cx, OP_BXOR, -1, e->span); break;
        case TK_SHL:    emit(cx, OP_SHL, -1, e->span); break;
        case TK_SHR:    emit(cx, OP_SHR, -1, e->span); break;
        default: break;
        }
        return res;
    }
    case N_UNARY: {
        STy ta = c_expr(cx, e->a);
        if (e->op == TK_BNOT) {
            /* Unary bitwise NOT (docs/02 section 3.6): the VM performs the int check
             * (E0501) at runtime, with no early compile-time error; the result is
             * always int. Bitwise operations are not constant-folded. */
            (void)ta;
            emit(cx, OP_BNOT, -1, e->span);
            return T_INT;
        }
        if (e->op == TK_MINUS) {
            if (ta != T_UNKNOWN && !ty_num(ta))
                diag_type_err(cx, TK_STAR, ta, e->a->span, ta, e->a->span);
            emit(cx, OP_NEG, -1, e->span);
            return ta;
        }
        if (ta != T_UNKNOWN && ta != T_BOOL)
            diag_type_err(cx, TK_NOT, T_BOOL, e->span, ta, e->a->span);
        emit(cx, OP_NOT, -1, e->span);
        return T_BOOL;
    }
    case N_CALL: {
        c_expr(cx, e->a);
        for (int i = 0; i < e->nitems; i++) c_expr(cx, e->items[i]);
        emit(cx, OP_CALL, e->nitems, e->span);
        if (e->a && e->a->kind == N_IDENT) return builtin_ret_type(e->a->name);
        return T_UNKNOWN;
    }
    case N_INDEX:
        c_expr(cx, e->a);
        c_expr(cx, e->b);
        emit(cx, OP_GET_INDEX, -1, e->span);
        return T_UNKNOWN;
    case N_FIELD: {
        c_expr(cx, e->a);
        int k = add_const(cx, v_str(e->name));
        emit(cx, OP_GET_FIELD, k, e->span);
        return T_UNKNOWN;
    }
    case N_LIST_LIT: {
        for (int i = 0; i < e->nitems; i++) c_expr(cx, e->items[i]);
        emit(cx, OP_MAKE_LIST, e->nitems, e->span);
        return T_LIST;
    }
    case N_MAP_LIT: {
        for (int i = 0; i < e->nitems; i++) c_expr(cx, e->items[i]);
        emit(cx, OP_MAKE_MAP, e->nitems / 2, e->span);
        return T_MAP;
    }
    case N_FN_EXPR: {
        int pi = compile_function(cx, e);
        emit(cx, OP_MAKE_CLOSURE, pi, e->span);
        return T_FN;
    }
    default:
        return T_UNKNOWN;
    }
}

/* ---------------- Statements ---------------- */
static void c_block(Cx *cx, Node *b)
{
    if (!b) return;
    for (int i = 0; i < b->nitems; i++) c_stmt(cx, b->items[i]);
}

static void push_pending(int **arr, int *n, int *cap, int idx)
{
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 8;
        int *na = siu_realloc(*arr, sizeof(int) * (size_t)nc);
        if (!na) return;
        *arr = na; *cap = nc;
    }
    (*arr)[(*n)++] = idx;
}

static void c_stmt(Cx *cx, Node *s)
{
    EFrame *f = fr(cx);
    switch (s->kind) {
    case N_LET: {
        STy t = c_expr(cx, s->a);
        /* A let captured inside a loop body: allocate a new cell each round before writing, so each round's closure captures an independent variable. */
        if (f->loopdepth > 0) {
            Proto *pr = fr_proto(cx);
            if (pr->boxed && s->sym_index >= 0 && s->sym_index < pr->nlocals
                && pr->boxed[s->sym_index])
                emit(cx, OP_NEWCELL, s->sym_index, s->span);
        }
        emit(cx, OP_STORE_LOCAL, s->sym_index, s->span);
        set_ty(cx, s->sym_index, t);
        break;
    }
    case N_FN_DECL: {
        int pi = compile_function(cx, s);
        emit(cx, OP_MAKE_CLOSURE, pi, s->span);
        emit(cx, OP_STORE_LOCAL, s->sym_index, s->span);
        set_ty(cx, s->sym_index, T_FN);
        break;
    }
    case N_BLOCK:
        c_block(cx, s);
        break;
    case N_IF: {
        c_expr(cx, s->a);
        emit(cx, OP_CHECK_BOOL, -1, s->a->span);
        int jel = emit(cx, OP_JUMP_IF_FALSE, -1, s->a->span);
        c_block(cx, s->b);
        int jend = -1;
        if (s->c) jend = emit(cx, OP_JUMP, -1, s->span);
        patch_jump(cx, jel, f->ncode);
        if (s->c) {
            if (s->c->kind == N_BLOCK) c_block(cx, s->c);
            else c_stmt(cx, s->c);
            patch_jump(cx, jend, f->ncode);
        }
        break;
    }
    case N_WHILE: {
        int top = f->ncode;
        c_expr(cx, s->a);
        emit(cx, OP_CHECK_BOOL, -1, s->a->span);
        int jel = emit(cx, OP_JUMP_IF_FALSE, -1, s->a->span);
        int nbrk = cx->nbrk, ncont = cx->ncont;
        f->loopdepth++;
        c_block(cx, s->b);
        f->loopdepth--;
        int back = emit(cx, OP_JUMP, 0, s->span);
        patch_jump(cx, back, top);
        int end = f->ncode;
        patch_jump(cx, jel, end);
        for (int i = nbrk; i < cx->nbrk; i++) patch_jump(cx, cx->brk[i], end);
        cx->nbrk = nbrk;
        for (int i = ncont; i < cx->ncont; i++) patch_jump(cx, cx->cont[i], top);
        cx->ncont = ncont;
        break;
    }
    case N_FOR: {
        c_expr(cx, s->a);
        emit(cx, OP_ITER_NEW, -1, s->span);
        int top = f->ncode;
        int jnext = emit(cx, OP_ITER_NEXT, -1, s->span);
        /* If the loop variable is captured (boxed) by an inner closure, allocate a
         * fresh cell each round before writing this iteration's element into it --
         * each round's closure captures an independent variable (Lua for semantics). */
        {
            Proto *pr = fr_proto(cx);
            if (pr->boxed && s->sym_index >= 0 && s->sym_index < pr->nlocals
                && pr->boxed[s->sym_index])
                emit(cx, OP_NEWCELL, s->sym_index, s->span);
        }
        emit(cx, OP_STORE_LOCAL, s->sym_index, s->span);
        int nbrk = cx->nbrk, ncont = cx->ncont;
        f->loopdepth++;
        c_block(cx, s->b);
        f->loopdepth--;
        int back = emit(cx, OP_JUMP, 0, s->span);
        patch_jump(cx, back, top);
        int end = f->ncode;          /* Index: POP at loop tail (only the break path uses it; the iter is still on the stack then) */
        int after_loop = end + 1;    /* Natural exit: when ITER_NEXT fails it has already popped the iter itself, so this POP must be skipped */
        patch_jump(cx, jnext, after_loop);
        emit(cx, OP_POP, -1, s->span);
        for (int i = nbrk; i < cx->nbrk; i++) patch_jump(cx, cx->brk[i], end);
        cx->nbrk = nbrk;
        for (int i = ncont; i < cx->ncont; i++) patch_jump(cx, cx->cont[i], top);
        cx->ncont = ncont;
        break;
    }
    case N_RETURN:
        if (s->a) {
            c_expr(cx, s->a);
            emit(cx, OP_RETURN, -1, s->span);
        } else {
            emit(cx, OP_RETURN_NIL, -1, s->span);
        }
        break;
    case N_BREAK: {
        int idx = emit(cx, OP_JUMP, -1, s->span);
        push_pending(&cx->brk, &cx->nbrk, &cx->capbrk, idx);
        break;
    }
    case N_CONTINUE: {
        int idx = emit(cx, OP_JUMP, -1, s->span);
        push_pending(&cx->cont, &cx->ncont, &cx->capcont, idx);
        break;
    }
    case N_IMPORT: {
        const char *modpath = s->a ? s->a->lit.as.s->data : s->name;
        int k = add_const(cx, v_str(modpath));
        emit(cx, OP_IMPORT, k, s->span);
        emit(cx, OP_STORE_LOCAL, s->sym_index, s->span);
        break;
    }
    case N_EXPORT:
        if (s->a) c_stmt(cx, s->a);
        break;
    case N_EXPR_STMT:
        c_expr(cx, s->a);
        emit(cx, OP_POP, -1, s->span);
        break;
    case N_ASSIGN: {
        Node *dst = s->a;
        if (dst->kind == N_IDENT) {
            STy t = c_expr(cx, s->b);
            if (dst->sym_kind == SYM_LOCAL) {
                emit(cx, OP_STORE_LOCAL, dst->sym_index, dst->span);
                set_ty(cx, dst->sym_index, t);
            } else if (dst->sym_kind == SYM_UPVAL) {
                emit(cx, OP_STORE_UPVAL, dst->sym_index, dst->span);
            }
        } else if (dst->kind == N_INDEX) {
            /* Evaluation order: container -> index -> value -> SET_INDEX */
            c_expr(cx, dst->a);
            c_expr(cx, dst->b);
            c_expr(cx, s->b);
            emit(cx, OP_SET_INDEX, -1, s->span);
        } else if (dst->kind == N_FIELD) {
            c_expr(cx, dst->a);
            c_expr(cx, s->b);
            int k = add_const(cx, v_str(dst->name));
            emit(cx, OP_SET_FIELD, k, s->span);
        }
        break;
    }
    default:
        break;
    }
}

/* ---------------- Function compilation ---------------- */
static int compile_function(Cx *cx, Node *fnn)
{
    FnScopeInfo *fi = fnn->fninfo;
    Proto *pr = proto_new(cx,
                          fnn->kind == N_FN_DECL ? fnn->name : "<anonymous>", fi);
    if (!pr) return 0;
    int idx = (int)(cx->prog->nprotos - 1);

    /* Whether a top-level function declaration (N_FN_DECL) or a lambda expression
     * (N_FN_EXPR), write the parameter names into pr->params. Otherwise the lambda's
     * proto has nparams>0 while params==NULL, and build_payload dereferences a null
     * pointer at bytecode.c:249 -> 0xC0000005 (crashfix package). */
    if (fnn->nitems > 0) {
        pr->params = siu_calloc((size_t)(fnn->nitems + 1), sizeof(char *));
        for (int i = 0; i < fnn->nitems; i++)
            pr->params[i] = siu_strdup(fnn->items[i]->name);
    }

    push_frame(cx, idx);
    cx->last_span = fnn->span;
    c_block(cx, fnn->b);
    emit(cx, OP_RETURN_NIL, -1, fnn->span);
    pop_frame(cx);
    return idx;
}

/* ================= Entry point ================= */
Program *siu_compile_entry(const char *entry_path, DiagList *diags, SourceSet *sources)
{
    ModuleGraph *g = resolver_build_graph(entry_path, diags, sources);
    if (!g) return NULL;
    if (dl_error_count(diags) > 0) {
        module_graph_free(g);
        return NULL;
    }

    Program *prog = program_new(sp_new());
    if (!prog) { oom_diag(diags); module_graph_free(g); return NULL; }

    Cx cx;
    memset(&cx, 0, sizeof cx);
    cx.prog = prog;
    cx.diags = diags;

    /* Record the real index of each module root proto in the protos table.
     * Note: the module root proto and its inner function protos live in the same
     * protos table, with the root created first and inner functions appended later;
     * md->proto must be a protos index, never a modules table index (the two go out
     * of sync when a module also defines functions, causing import to push the wrong
     * proto frame). */
    ModuleUnit **mp_unit = NULL;
    int         *mp_proto = NULL;
    int          mp_n = 0, mp_cap = 0;

    for (size_t i = 0; i < mg_count(g); i++) {
        ModuleUnit *u = mg_at(g, i);
        if (u->is_builtin || !u->ast) continue;
        Proto *pr = proto_new(&cx, u->name, u->ast->fninfo);
        if (!pr) continue;
        int root_proto_idx = (int)prog->nprotos - 1; /* The item just appended by proto_new */
        if (mp_n >= mp_cap) {
            int nc = mp_cap ? mp_cap * 2 : 8;
            ModuleUnit **nu = siu_realloc(mp_unit, sizeof(ModuleUnit *) * (size_t)nc);
            int *np = siu_realloc(mp_proto, sizeof(int) * (size_t)nc);
            if (!nu || !np) {
                siu_free(nu); siu_free(np);
                if (nu) mp_unit = nu;
                continue;
            }
            mp_unit = nu; mp_proto = np; mp_cap = nc;
        }
        mp_unit[mp_n] = u;
        mp_proto[mp_n] = root_proto_idx;
        mp_n++;
        if (u->nexports > 0) {
            pr->exports = siu_calloc(1, sizeof(ExportDesc) * (size_t)u->nexports);
            for (int e = 0; e < u->nexports; e++) {
                pr->exports[e].name = siu_strdup(u->exports[e].name);
                pr->exports[e].slot = u->exports[e].slot;
            }
            pr->nexports = u->nexports;
        }

        push_frame(&cx, root_proto_idx);
        cx.last_span = span_none();
        c_block(&cx, u->ast);
        if (u->is_entry) emit(&cx, OP_HALT, -1, span_none());
        else emit(&cx, OP_RETURN_NIL, -1, span_none());
        pop_frame(&cx);
    }

    for (size_t i = 0; i < mg_count(g); i++) {
        ModuleUnit *u = mg_at(g, i);
        if (u->is_builtin || !u->ast) continue;
        if (prog->nmodules >= cx.modcap) {
            int nc = cx.modcap ? cx.modcap * 2 : 4;
            ModuleDesc *nm = siu_realloc(prog->modules, sizeof(ModuleDesc) * (size_t)nc);
            if (!nm) break;
            prog->modules = nm; cx.modcap = nc;
        }
        ModuleDesc *md = &prog->modules[prog->nmodules++];
        md->path = siu_strdup(u->path);
        md->name = siu_strdup(u->name);
        int pidx = -1;
        for (int k = 0; k < mp_n; k++)
            if (mp_unit[k] == u) { pidx = mp_proto[k]; break; }
        md->proto = pidx;
        md->is_entry = u->is_entry;
    }
    prog->entry = siu_strdup("main");
    {
        const char *slash = strrchr(entry_path, '/');
        const char *bs = strrchr(entry_path, '\\');
        const char *sep = NULL;
        if (slash && bs) sep = slash > bs ? slash : bs;
        else sep = slash ? slash : bs;
        prog->source_root = sep ? siu_strndup(entry_path, (size_t)(sep - entry_path))
                                : siu_strdup(".");
    }

    siu_free(cx.brk);
    siu_free(cx.cont);
    siu_free(cx.spantab);
    siu_free(mp_unit);
    siu_free(mp_proto);
    module_graph_free(g);

    if (dl_error_count(diags) > 0) {
        program_free(prog);
        return NULL;
    }
    return prog;
}
