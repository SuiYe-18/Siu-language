/* Siu stack-based virtual machine (docs/05 in full, docs/03 §3.5/§4, docs/07 §4)
 *
 * Design notes:
 *  - Siu calling Siu always goes through a heap frame stack (vm->frames dynamic array), a single for(;;) loop, never C recursion.
 *  - The only permitted C re-entry: a stdlib native callback embeds run-until through vm_call_value (with explicit bounds).
 *  - Every runtime error goes through vm_raise/vm_internal, becomes a Diagnostic inside the VM and returns SIU_ERR;
 *    the dispatch layer never asserts, aborts or dereferences NULL.
 *  - Allocation failure always becomes E9000 'out of memory'; never a crash.
 *
 * Cell lifetime rules (paired with value.c):
 *  - cell_new() returns rc=1; closure upvals[i] holds one reference (cell_retain on assignment).
 *  - When a frame returns, each heap (boxed) slot is cell_release'd once; a Cell captured by a closure survives thanks to the closure's own reference.
 *  - closure_release (implemented in value.c) must cell_release every upval.
 */
#include "vm.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bytecode.h"
#include "common.h"
#include "diag.h"
#include "errors.h"
#include "stdlib.h"
#include "utf8.h"
#include "siu/version.h"

/* ------------------------------------------------------------------ */
/* Constants                                                           */
/* ------------------------------------------------------------------ */
#define VM_INIT_STACK   256
#define VM_INIT_FRAMES  64
#define VM_BUILTIN_N    12
#define VM_ERR_TRACE    64   /* Diagnostic.trace capacity limit */
#define VM_INT_TRACE    12   /* E9000 keeps at most 12 compact internal frames */

/* The iterator on the value stack is represented as a List of exactly 4 elements
 *   [0] kind: 0=list, 1=str, 2=map
 *   [1] source（retain）
 *   [2] index（mutable，int）
 *   [3] snapshot_len（int）
 */
enum { ITER_LIST = 0, ITER_STR = 1, ITER_MAP = 2 };

/* ------------------------------------------------------------------ */
/* Frames and the VM                                                    */
/* ------------------------------------------------------------------ */
typedef struct Frame {
    Proto    *proto;
    int       pc;
    Cell    **locals;        /* nlocals slot pointers */
    Cell     *local_store;   /* contiguous array for non-boxed slots (nlocals entries) */
    int       nlocals;
    size_t    stack_base;    /* starting point on the value stack */
    Closure  *closure;       /* the frame holds one reference */
    Span      call_span;     /* the CALL span that entered this frame (none for the entry frame) */
    bool      is_module_root;
    bool      ret_module;     /* whether a module root returns the Module as its value */
    const char *module_path; /* module root only: taken from the Program, never freed */
    const char *module_name;
} Frame;

struct VM {
    Program   *prog;
    bool       trace_mode;
    int64_t    step_limit;
    int64_t    steps;

    Value     *stack;
    size_t     stack_len;
    size_t     stack_cap;

    Frame     *frames;
    int        nframes;
    int        frames_cap;

    Diagnostic err;
    bool       has_err;

    Map       *module_cache;          /* path/name(str) -> Module Value */
    Closure   *builtins[VM_BUILTIN_N];

    int        argc;
    char     **argv;
    SourceSet *sources;
    bool       no_warn;
    int        suppressed;
    int        exit_code;
    bool       exited;
};

/* ------------------------------------------------------------------ */
/* Cell lifetime (closure_release in value.c releases upvals)          */
/* ------------------------------------------------------------------ */
static Cell *cell_new(Value v)
{
    Cell *c = siu_malloc(sizeof(Cell));
    if (!c) return NULL;
    c->rc = 1;
    c->v = v;
    return c;
}
static void cell_retain(Cell *c) { if (c) c->rc++; }
static void cell_release(Cell *c)
{
    if (!c) return;
    if (--c->rc == 0) {
        value_release(c->v);
        siu_free(c);
    }
}

/* Closure refcount helpers (value.h does not declare retain; touch rc directly and pair it with closure_release) */
static void closure_keep(Closure *fn) { if (fn) fn->rc++; }

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */
static char *vm_vformat(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) return siu_strdup("(message formatting failed)");
    char *s = siu_malloc((size_t)n + 1u);
    if (!s) return NULL;
    vsnprintf(s, (size_t)n + 1u, fmt, ap);
    return s;
}

static const Span *vm_ispan(VM *vm, const Insn *ins)
{
    if (!vm->prog) return NULL;
    if (ins->span >= 0 && ins->span < vm->prog->nspans)
        return &vm->prog->spans[ins->span];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Writing diagnostics                                                 */
/* ------------------------------------------------------------------ */
void vm_clear_error(VM *vm)
{
    if (!vm) return;
    if (!vm->has_err) return;
    siu_free(vm->err.message);
    siu_free(vm->err.help);
    for (int i = 0; i < vm->err.nnotes; i++) siu_free(vm->err.notes[i]);
    /* secondary[].label holds interned/const strings that the VM never frees */
    siu_free(vm->err.extra);
    memset(&vm->err, 0, sizeof(vm->err));
    vm->has_err = false;
}

bool vm_has_error(const VM *vm) { return vm && vm->has_err; }
const Diagnostic *vm_error(const VM *vm) { return vm && vm->has_err ? &vm->err : NULL; }

Status vm_raise(VM *vm, const Span *span, const char *code, const char *fmt, ...)
{
    vm_clear_error(vm);
    vm->err.severity = SEV_ERROR;
    vm->err.phase = PH_RUNTIME;
    vm->err.code = code;
    va_list ap;
    va_start(ap, fmt);
    vm->err.message = vm_vformat(fmt, ap);
    va_end(ap);
    if (span) diag_primary(&vm->err, *span, NULL);
    if (!vm->err.message) {
        /* Formatting itself ran out of memory: degrade to plain words */
        vm->err.message = siu_strdup("out of memory");
    }
    vm->has_err = true;
    return SIU_ERR;
}

Status vm_internal(VM *vm, const char *internal_id, const char *fmt, ...)
{
    vm_clear_error(vm);
    vm->err.severity = SEV_ERROR;
    vm->err.phase = PH_INTERNAL;
    vm->err.code = SIU_E9000;
    va_list ap;
    va_start(ap, fmt);
    vm->err.message = vm_vformat(fmt, ap);
    va_end(ap);
    if (!vm->err.message) vm->err.message = siu_strdup("out of memory");
    if (internal_id)
        diag_note(&vm->err, "internal error id: %s", internal_id);
    diag_note(&vm->err, "This is a defect in Siu, not a problem in your code");
    diag_note(&vm->err, "Siu %s (author %s, build %s / %s)",
              SIU_VERSION, SIU_AUTHOR, __DATE__, __VERSION__);
    vm->has_err = true;
    return SIU_ERR;
}

/* Pick the real source position of a frame for the stack trace.
 *  - Normal function frames / imported module root frames: call_span is already the real call site (the span
 *    of the CALL/IMPORT instruction); use it as is, behaviour unchanged.
 *  - The entry module root frame (pushed by vm_run) has no caller and its call_span is span_none(), which would otherwise
 *    print as "at main (?:0:0)". Here fall back to the real position of the frame's current instruction from the span table; if that
 *    instruction is a trailing HALT/RETURN_NIL with span=-1, fall back further to the module's first instruction; only when none is available keep none.
 * Everything comes from real records in prog->spans[]; line and column are never hard-coded. */
static Span vm_frame_display_span(VM *vm, Frame *fr)
{
    if (span_valid(fr->call_span)) return fr->call_span;
    if (fr->proto) {
        if (fr->pc >= 0 && fr->pc < fr->proto->ncode) {
            const Span *cur = vm_ispan(vm, &fr->proto->code[fr->pc]);
            if (cur && span_valid(*cur)) return *cur;
        }
        if (fr->proto->ncode > 0) {
            const Span *first = vm_ispan(vm, &fr->proto->code[0]);
            if (first && span_valid(*first)) return *first;
        }
    }
    return fr->call_span;
}

static void vm_attach_trace(VM *vm, bool internal)
{
    int limit = internal ? VM_INT_TRACE : VM_ERR_TRACE;
    for (int i = vm->nframes - 1; i >= 0 && vm->err.ntrace < limit; i--) {
        Frame *fr = &vm->frames[i];
        Span s = vm_frame_display_span(vm, fr);
        diag_trace_add(&vm->err,
                       fr->proto ? fr->proto->name : "?",
                       s.file ? s.file : "?",
                       s.line, s.col);
    }
}

/* ------------------------------------------------------------------ */
/* Value stack                                                         */
/* ------------------------------------------------------------------ */
static Status vm_push(VM *vm, Frame *fr, Value v)
{
    if (vm->stack_len >= vm->stack_cap) {
        size_t nc = vm->stack_cap ? vm->stack_cap * 2u : VM_INIT_STACK;
        Value *p = (Value *)siu_realloc(vm->stack, nc * sizeof(Value));
        if (!p) {
            value_release(v);
            return vm_internal(vm, "vm-oom", "out of memory");
        }
        vm->stack = p;
        vm->stack_cap = nc;
    }
    vm->stack[vm->stack_len++] = v;
    if (fr && fr->proto &&
        (vm->stack_len - fr->stack_base) > (size_t)fr->proto->max_stack) {
        return vm_internal(vm, "vm-stack-overflow",
                           "stack use exceeds the function's declared limit (max_stack)");
    }
    return SIU_OK;
}

static Value vm_pop(VM *vm)
{
    if (vm->stack_len == 0) {
        /* Stack underflow means a broken internal invariant */
        Value nil = v_nil();
        (void)vm_internal(vm, "vm-stack-underflow", "the value stack is empty but a pop was attempted");
        return nil;
    }
    return vm->stack[--vm->stack_len];
}

static Value vm_peek(VM *vm, size_t off)
{
    return vm->stack[vm->stack_len - 1u - off];
}

/* Import constants are relative paths from the source; the module table stores paths resolved against the entry.
 * The two match when they are equal as whole strings or when one is a suffix of the other bounded by a separator. */
static bool module_path_matches(const char *path, const char *name)
{
    size_t pl, nl;
    if (!path || !name) return false;
    if (strcmp(path, name) == 0) return true;
    pl = strlen(path);
    nl = strlen(name);
    if (nl == 0 || nl >= pl) return false;
    {
        const char *suf = path + (pl - nl);
        char prev;
        if (strcmp(suf, name) != 0) return false;
        prev = suf[-1];
        return prev == '/' || prev == '\\';
    }
}

/* ------------------------------------------------------------------ */
/* Frames                                                              */
/* ------------------------------------------------------------------ */
static void vm_free_frame(Frame *fr)
{
    if (!fr) return;
    if (fr->locals && fr->proto) {
        for (int i = 0; i < fr->nlocals; i++) {
            if (fr->proto->boxed && fr->proto->boxed[i]) {
                cell_release(fr->locals[i]);
            } else {
                value_release(fr->local_store[i].v);
            }
        }
    }
    siu_free(fr->locals);
    siu_free(fr->local_store);
    if (fr->closure) closure_release(fr->closure);
}

/* Push a frame. When closure is NULL a fresh empty closure is created for the frame. Ownership of args transfers to the frame. */
static Status vm_push_frame(VM *vm, Proto *proto, Closure *closure, Span call_span,
                            bool is_module_root, bool ret_module, ModuleDesc *md,
                            const Value *args, int argc)
{
    if (vm->nframes >= SIU_MAX_CALL_DEPTH) {
        return vm_raise(vm, &call_span, SIU_E0516,
                        "call depth too deep (exceeds %d levels)", SIU_MAX_CALL_DEPTH);
    }
    if (vm->nframes >= vm->frames_cap) {
        int nc = vm->frames_cap ? vm->frames_cap * 2 : VM_INIT_FRAMES;
        Frame *p = (Frame *)siu_realloc(vm->frames, (size_t)nc * sizeof(Frame));
        if (!p) return vm_internal(vm, "vm-oom", "out of memory");
        vm->frames = p;
        vm->frames_cap = nc;
    }
    Frame *fr = &vm->frames[vm->nframes++];
    memset(fr, 0, sizeof(*fr));
    fr->proto = proto;
    fr->pc = 0;
    fr->nlocals = proto->nlocals;
    fr->stack_base = vm->stack_len;
    fr->call_span = call_span;
    fr->is_module_root = is_module_root;
    fr->ret_module = ret_module;
    fr->module_path = md ? md->path : NULL;
    fr->module_name = md ? md->name : NULL;

    if (closure) {
        closure_keep(closure);
        fr->closure = closure;
    } else {
        fr->closure = closure_new(proto, 0);
        if (!fr->closure) { vm->nframes--; return vm_internal(vm, "vm-oom", "out of memory"); }
    }

    int nl = proto->nlocals;
    fr->locals = (Cell **)siu_malloc(sizeof(Cell *) * (size_t)(nl > 0 ? nl : 1));
    fr->local_store = (Cell *)siu_calloc((size_t)(nl > 0 ? nl : 1), sizeof(Cell));
    if (!fr->locals || !fr->local_store) {
        vm_free_frame(fr);
        vm->nframes--;
        return vm_internal(vm, "vm-oom", "out of memory");
    }
    for (int i = 0; i < nl; i++) {
        fr->local_store[i].rc = 0;
        fr->local_store[i].v = v_nil();
        if (proto->boxed && proto->boxed[i]) {
            Cell *c = cell_new(v_nil());
            if (!c) {
                /* Roll back the slots already created */
                for (int j = 0; j < i; j++) {
                    if (proto->boxed && proto->boxed[j]) cell_release(fr->locals[j]);
                    else value_release(fr->local_store[j].v);
                }
                vm_free_frame(fr);
                vm->nframes--;
                return vm_internal(vm, "vm-oom", "out of memory");
            }
            fr->locals[i] = c;
        } else {
            fr->locals[i] = &fr->local_store[i];
        }
    }
    for (int i = 0; i < argc && i < nl; i++)
        fr->locals[i]->v = args[i];
    return SIU_OK;
}

/* Build the module export table and produce a Module value (called when a module root frame returns). */
static Status vm_finalize_module(VM *vm, Frame *fr, Value *ret_out)
{
    Map *exports = map_new();
    if (!exports) return vm_internal(vm, "vm-oom", "out of memory");
    bool ok = true;
    for (int i = 0; i < fr->proto->nexports; i++) {
        ExportDesc *e = &fr->proto->exports[i];
        Value ev = fr->locals[e->slot]->v;
        value_retain(ev);
        if (!map_set(exports, e->name, ev)) {
            value_release(ev);
            ok = false;
            break;
        }
    }
    if (!ok) { map_release(exports); return vm_internal(vm, "vm-oom", "out of memory"); }
    Module *mod = module_new(fr->module_name, exports);
    if (!mod) { map_release(exports); return vm_internal(vm, "vm-oom", "out of memory"); }
    Value mv = v_module(mod); /* takes over exports, rc=1 */
    if (fr->module_path) {
        /* Take one more reference into the cache (map_set takes over the value passed in) so the cache does not dangle once the caller releases */
        value_retain(mv);
        if (!map_set(vm->module_cache, fr->module_path, mv)) {
            /* When map_set fails it has already released that extra reference; mv still belongs to the caller, so just skip the cache */
        }
    }
    *ret_out = mv;
    return SIU_OK;
}

/* Frame return: free the frame and push the return value back onto the caller's stack. */
static Status vm_do_return(VM *vm, Value rv)
{
    Frame *fr = &vm->frames[vm->nframes - 1];
    if (fr->is_module_root) {
        Value mv = v_nil();
        Status st = vm_finalize_module(vm, fr, &mv);
        if (st != SIU_OK) { value_release(rv); return st; }
        if (fr->ret_module) {
            value_release(rv);
            rv = mv;
        } else {
            value_release(mv); /* entry script: do not return the Module as a value */
        }
    }
    size_t base = fr->stack_base;
    vm_free_frame(fr);
    vm->nframes--;
    vm->stack_len = base;
    Frame *caller = vm->nframes > 0 ? &vm->frames[vm->nframes - 1] : NULL;
    return vm_push(vm, caller, rv);
}

/* ------------------------------------------------------------------ */
/* Runtime error helpers (with span)                                   */
/* ------------------------------------------------------------------ */
static Status vm_err_type(VM *vm, const Span *sp, const char *code,
                          const char *op, Value *a, Value *b)
{
    char msg[160];
    snprintf(msg, sizeof(msg), "operator '%s' does not support %s and %s",
             op, vtype_name(a->type), vtype_name(b->type));
    Status st = vm_raise(vm, sp, code, "%s", msg);
    if (a->type == V_STR || b->type == V_STR || a->type == V_INT || a->type == V_FLOAT)
        diag_help(&vm->err, "concatenate with str(x) .. str(y), or unify the operands with float(x)");
    return st;
}

/* ------------------------------------------------------------------ */
/* Instruction dispatch                                                */
/* ------------------------------------------------------------------ */
static Status vm_dispatch(VM *vm, Frame *fr, const Insn *ins)
{
    Proto *p = fr->proto;
    Program *prog = vm->prog;
    const Span *sp = vm_ispan(vm, ins);
    int op = ins->op;
    int oper = ins->operand;

    switch (op) {
    case OP_NOP:
        return SIU_OK;

    case OP_CONST: {
        if (oper < 0 || oper >= p->nconsts)
            return vm_internal(vm, "vm-const-oob", "constant index out of bounds");
        Value c = p->consts[oper];
        value_retain(c);
        return vm_push(vm, fr, c);
    }

    case OP_LOAD_LOCAL: {
        if (oper < 0 || oper >= fr->nlocals)
            return vm_internal(vm, "vm-local-oob", "local slot index out of bounds");
        Value v = fr->locals[oper]->v;
        value_retain(v);
        return vm_push(vm, fr, v);
    }

    case OP_STORE_LOCAL: {
        if (oper < 0 || oper >= fr->nlocals)
            return vm_internal(vm, "vm-local-oob", "local slot index out of bounds");
        Value v = vm_pop(vm);
        Value old = fr->locals[oper]->v;
        fr->locals[oper]->v = v;
        value_release(old);
        return SIU_OK;
    }

    case OP_NEWCELL: {
        /* When slot oper is already boxed, replace it with a fresh cell that carries the old value.
         * Unboxed slots are a no-op. Purpose: give every loop iteration its own
         * cell for captured loop variables and body-level lets, so closures created in each iteration capture independent variables (Lua for semantics).
         * The old cell is not released: closures created this round still hold it, and the frame gives up its own reference. */
        if (oper < 0 || oper >= fr->nlocals)
            return vm_internal(vm, "vm-local-oob", "local slot index out of bounds");
        if (fr->proto->boxed && fr->proto->boxed[oper]) {
            Cell *old = fr->locals[oper];
            value_retain(old->v);
            Cell *nc = cell_new(old->v);
            if (!nc) { value_release(old->v); return vm_internal(vm, "vm-oom", "out of memory"); }
            fr->locals[oper] = nc;
            cell_release(old);
        }
        return SIU_OK;
    }

    case OP_LOAD_UPVAL: {
        if (oper < 0 || oper >= fr->closure->nupvals)
            return vm_internal(vm, "vm-upval-oob", "upvalue index out of bounds");
        Value v = fr->closure->upvals[oper]->v;
        value_retain(v);
        return vm_push(vm, fr, v);
    }

    case OP_STORE_UPVAL: {
        if (oper < 0 || oper >= fr->closure->nupvals)
            return vm_internal(vm, "vm-upval-oob", "upvalue index out of bounds");
        Value v = vm_pop(vm);
        Value old = fr->closure->upvals[oper]->v;
        fr->closure->upvals[oper]->v = v;
        value_release(old);
        return SIU_OK;
    }

    case OP_LOAD_BUILTIN: {
        if (oper < 0 || oper >= VM_BUILTIN_N || !vm->builtins[oper])
            return vm_internal(vm, "vm-builtin-oob", "builtin function index out of bounds");
        closure_keep(vm->builtins[oper]);
        return vm_push(vm, fr, v_closure(vm->builtins[oper]));
    }

    case OP_POP: {
        Value v = vm_pop(vm);
        value_release(v);
        return SIU_OK;
    }

    case OP_DUP: {
        Value v = vm_peek(vm, 0);
        value_retain(v);
        return vm_push(vm, fr, v);
    }

    case OP_MAKE_LIST: {
        int n = oper;
        if (n < 0) return vm_internal(vm, "vm-makelist", "illegal MAKE_LIST operand");
        List *l = list_new();
        if (!l) return vm_internal(vm, "vm-oom", "out of memory");
        Value *tmp = NULL;
        if (n > 0) {
            tmp = (Value *)siu_malloc(sizeof(Value) * (size_t)n);
            if (!tmp) { list_release(l); return vm_internal(vm, "vm-oom", "out of memory"); }
            for (int i = 0; i < n; i++) tmp[i] = vm_pop(vm);
            /* Bottom-to-top order: tmp[0] is the top of the stack, so push in reverse */
            for (int i = n - 1; i >= 0; i--) {
                if (!list_push(l, tmp[i])) {
                    for (int j = i; j >= 0; j--) value_release(tmp[j]);
                    siu_free(tmp);
                    list_release(l);
                    return vm_internal(vm, "vm-oom", "out of memory");
                }
            }
            siu_free(tmp);
        }
        return vm_push(vm, fr, v_list(l));
    }

    case OP_MAKE_MAP: {
        int n = oper;
        if (n < 0) return vm_internal(vm, "vm-makemap", "illegal MAKE_MAP operand");
        Map *m = map_new();
        if (!m) return vm_internal(vm, "vm-oom", "out of memory");
        for (int j = n - 1; j >= 0; j--) {
            Value v = vm_pop(vm);
            Value k = vm_pop(vm);
            if (k.type != V_STR) {
                char msg[160];
                snprintf(msg, sizeof(msg),
                         "the key of map pair %d must be a string, got %s",
                         j + 1, vtype_name(k.type));
                value_release(k);
                value_release(v);
                map_release(m);
                return vm_raise(vm, sp, SIU_E0515, "%s", msg);
            }
            if (!map_set(m, k.as.s->data, v)) {
                value_release(k);
                map_release(m);
                return vm_internal(vm, "vm-oom", "out of memory");
            }
            value_release(k);
        }
        return vm_push(vm, fr, v_map(m));
    }

    case OP_MAKE_CLOSURE: {
        if (oper < 0 || oper >= prog->nprotos)
            return vm_internal(vm, "vm-proto-oob", "prototype index out of bounds");
        Proto *cp = &prog->protos[oper];
        Closure *cl = closure_new(cp, cp->nupvals);
        if (!cl) return vm_internal(vm, "vm-oom", "out of memory");
        for (int i = 0; i < cp->nupvals; i++) {
            UpvalDesc *u = &cp->upvals[i];
            Cell *src;
            if (u->from_local) {
                if (u->index < 0 || u->index >= fr->nlocals) {
                    closure_release(cl);
                    return vm_internal(vm, "vm-upval-capture", "captured local slot out of bounds");
                }
                src = fr->locals[u->index];
            } else {
                if (u->index < 0 || u->index >= fr->closure->nupvals) {
                    closure_release(cl);
                    return vm_internal(vm, "vm-upval-capture", "pass-through upvalue out of bounds");
                }
                src = fr->closure->upvals[u->index];
            }
            cell_retain(src);
            cl->upvals[i] = src;
        }
        return vm_push(vm, fr, v_closure(cl));
    }

    case OP_GET_FIELD: {
        if (oper < 0 || oper >= p->nconsts || p->consts[oper].type != V_STR)
            return vm_internal(vm, "vm-field-key", "illegal field-name constant");
        const char *name = p->consts[oper].as.s->data;
        Value obj = vm_pop(vm);
        if (obj.type == V_MODULE) {
            Value fv;
            if (map_get(obj.as.mod->exports, name, &fv)) {
                value_release(obj);
                return vm_push(vm, fr, fv);
            }
            /* E0310: list the real exports (at most 8) */
            Status st = vm_raise(vm, sp, SIU_E0310,
                                 "module '%s' does not export '%s'",
                                 obj.as.mod->name ? obj.as.mod->name : "?", name);
            size_t n = map_len(obj.as.mod->exports);
            char note[256];
            int w = 0;
            w += snprintf(note + w, sizeof(note) - (size_t)w, "available exports: ");
            size_t lim = n < 8 ? n : 8;
            for (size_t i = 0; i < lim; i++) {
                const char *k = map_key_at(obj.as.mod->exports, i);
                if (k) w += snprintf(note + w, sizeof(note) - (size_t)w,
                                     "%s\"%s\"", i ? " " : "", k);
            }
            if (n > 8) snprintf(note + w, sizeof(note) - (size_t)w, " …");
            diag_note(&vm->err, "%s", note);
            value_release(obj);
            return st;
        }
        if (obj.type == V_MAP) {
            Value fv;
            if (map_get(obj.as.m, name, &fv)) {
                value_release(obj);
                return vm_push(vm, fr, fv);
            }
            const char *near = map_nearest_key(obj.as.m, name);
            Status st = vm_raise(vm, sp, SIU_E0504, "the map has no key '%s'", name);
            if (near) diag_note(&vm->err, "did you mean '%s'?", near);
            value_release(obj);
            return st;
        }
        if (obj.type == V_NIL) {
            value_release(obj);
            return vm_raise(vm, sp, SIU_E0514, "nil has no field '%s'", name);
        }
        value_release(obj);
        return vm_raise(vm, sp, SIU_E0507, "%s has no field '%s'",
                        vtype_name(obj.type), name);
    }

    case OP_SET_FIELD: {
        if (oper < 0 || oper >= p->nconsts || p->consts[oper].type != V_STR)
            return vm_internal(vm, "vm-field-key", "illegal field-name constant");
        const char *name = p->consts[oper].as.s->data;
        Value v = vm_pop(vm);
        Value obj = vm_pop(vm);
        if (obj.type == V_MAP) {
            if (!map_set(obj.as.m, name, v)) {
                value_release(v);
                value_release(obj);
                return vm_internal(vm, "vm-oom", "out of memory");
            }
            value_release(obj);
            return SIU_OK;
        }
        if (obj.type == V_STR) {
            value_release(v); value_release(obj);
            return vm_raise(vm, sp, SIU_E0512, "strings are immutable; a field cannot be assigned");
        }
        if (obj.type == V_NIL) {
            value_release(v); value_release(obj);
            return vm_raise(vm, sp, SIU_E0514, "a field cannot be written on nil '%s'", name);
        }
        value_release(v); value_release(obj);
        return vm_raise(vm, sp, SIU_E0507, "a field cannot be written on %s '%s'",
                        vtype_name(obj.type), name);
    }

    case OP_GET_INDEX: {
        Value idx = vm_pop(vm);
        Value obj = vm_pop(vm);
        if (obj.type == V_NIL) {
            value_release(idx); value_release(obj);
            return vm_raise(vm, sp, SIU_E0514, "nil has no index");
        }
        if (obj.type == V_LIST) {
            if (idx.type != V_INT) {
                value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0501,
                                "a list index must be int, got %s", vtype_name(idx.type));
            }
            int64_t i = idx.as.i;
            if (i < 0 || (size_t)i >= obj.as.l->len) {
                value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0503,
                                "index %lld out of range (length %lld, valid 0..%lld)",
                                (long long)i, (long long)obj.as.l->len,
                                (long long)(obj.as.l->len ? obj.as.l->len - 1 : 0));
            }
            Value item = obj.as.l->items[(size_t)i];
            value_retain(item);
            value_release(idx); value_release(obj);
            return vm_push(vm, fr, item);
        }
        if (obj.type == V_MAP) {
            if (idx.type != V_STR) {
                value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0501,
                                "a map key must be str, got %s", vtype_name(idx.type));
            }
            Value fv;
            if (map_get(obj.as.m, idx.as.s->data, &fv)) {
                value_release(idx); value_release(obj);
                return vm_push(vm, fr, fv);
            }
            const char *near = map_nearest_key(obj.as.m, idx.as.s->data);
            Status st = vm_raise(vm, sp, SIU_E0504, "the map has no key '%s'",
                                 idx.as.s->data);
            if (near) diag_note(&vm->err, "did you mean '%s'?", near);
            value_release(idx); value_release(obj);
            return st;
        }
        if (obj.type == V_STR) {
            if (idx.type != V_INT) {
                value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0501,
                                "a string index must be int, got %s", vtype_name(idx.type));
            }
            int64_t i = idx.as.i;
            size_t cp = obj.as.s->len_cp;
            if (i < 0 || (size_t)i >= cp) {
                value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0503,
                                "index %lld out of range (length %lld, valid 0..%lld)",
                                (long long)i, (long long)cp, (long long)(cp ? cp - 1 : 0));
            }
            size_t boff = utf8_byte_of_cp(obj.as.s->data, obj.as.s->len_bytes, (size_t)i);
            uint32_t ch = 0;
            size_t nxt = 0;
            if (!utf8_decode_at(obj.as.s->data, obj.as.s->len_bytes, boff, &ch, &nxt)) {
                value_release(idx); value_release(obj);
                return vm_internal(vm, "vm-utf8", "string code point decoding failed");
            }
            char *cbuf = utf8_encode_cp(ch, NULL);
            value_release(idx); value_release(obj);
            if (!cbuf) return vm_internal(vm, "vm-oom", "out of memory");
            Value sv = v_str(cbuf);
            siu_free(cbuf);
            if (sv.type == V_NIL) return vm_internal(vm, "vm-oom", "out of memory");
            return vm_push(vm, fr, sv);
        }
        value_release(idx); value_release(obj);
        return vm_raise(vm, sp, SIU_E0507, "%s cannot be indexed", vtype_name(obj.type));
    }

    case OP_SET_INDEX: {
        Value v = vm_pop(vm);
        Value idx = vm_pop(vm);
        Value obj = vm_pop(vm);
        if (obj.type == V_STR) {
            value_release(v); value_release(idx); value_release(obj);
            return vm_raise(vm, sp, SIU_E0512, "a string cannot be assigned by index");
        }
        if (obj.type == V_NIL) {
            value_release(v); value_release(idx); value_release(obj);
            return vm_raise(vm, sp, SIU_E0514, "an index cannot be written on nil");
        }
        if (obj.type == V_LIST) {
            if (idx.type != V_INT) {
                value_release(v); value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0501,
                                "a list index must be int, got %s", vtype_name(idx.type));
            }
            int64_t i = idx.as.i;
            if (i < 0 || (size_t)i >= obj.as.l->len) {
                value_release(v); value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0503,
                                "index %lld out of range (length %lld, valid 0..%lld)",
                                (long long)i, (long long)obj.as.l->len,
                                (long long)(obj.as.l->len ? obj.as.l->len - 1 : 0));
            }
            Value old = obj.as.l->items[(size_t)i];
            obj.as.l->items[(size_t)i] = v;
            value_release(old);
            value_release(idx); value_release(obj);
            return SIU_OK;
        }
        if (obj.type == V_MAP) {
            if (idx.type != V_STR) {
                value_release(v); value_release(idx); value_release(obj);
                return vm_raise(vm, sp, SIU_E0501,
                                "a map key must be str, got %s", vtype_name(idx.type));
            }
            if (!map_set(obj.as.m, idx.as.s->data, v)) {
                value_release(v); value_release(idx); value_release(obj);
                return vm_internal(vm, "vm-oom", "out of memory");
            }
            value_release(idx); value_release(obj);
            return SIU_OK;
        }
        value_release(v); value_release(idx); value_release(obj);
        return vm_raise(vm, sp, SIU_E0507, "%s cannot be assigned by index", vtype_name(obj.type));
    }

    case OP_ADD:
    case OP_SUB:
    case OP_MUL:
    case OP_DIV:
    case OP_MOD: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        const char *opname =
            op == OP_ADD ? "+" : op == OP_SUB ? "-" :
            op == OP_MUL ? "*" : op == OP_DIV ? "/" : "%";
        bool ints = (a.type == V_INT && b.type == V_INT);
        bool flts = (a.type == V_FLOAT && b.type == V_FLOAT);
        if (!ints && !flts) {
            Status st = vm_err_type(vm, sp, SIU_E0501, opname, &a, &b);
            value_release(a); value_release(b);
            return st;
        }
        if (ints) {
            int64_t x = a.as.i, y = b.as.i, r = 0;
            bool ovf = false;
            switch (op) {
            case OP_ADD: ovf = i64_add_overflow(x, y, &r); break;
            case OP_SUB: ovf = i64_sub_overflow(x, y, &r); break;
            case OP_MUL: ovf = i64_mul_overflow(x, y, &r); break;
            case OP_MOD:
                if (y == 0) {
                    value_release(a); value_release(b);
                    return vm_raise(vm, sp, SIU_E0502,
                                    "division by zero (%lld %s %lld)",
                                    (long long)x, opname, (long long)y);
                }
                r = x % y; break;
            case OP_DIV:
                if (y == 0) {
                    value_release(a); value_release(b);
                    return vm_raise(vm, sp, SIU_E0502,
                                    "division by zero (%lld %s %lld)",
                                    (long long)x, opname, (long long)y);
                }
                value_release(a); value_release(b);
                return vm_push(vm, fr, v_float((double)x / (double)y));
            default: break;
            }
            if (ovf) {
                value_release(a); value_release(b);
                return vm_raise(vm, sp, SIU_E0511,
                                "integer overflow: %lld %s %lld exceeds the 64-bit range",
                                (long long)x, opname, (long long)y);
            }
            value_release(a); value_release(b);
            return vm_push(vm, fr, v_int(r));
        }
        /* float */
        double x = a.as.f, y = b.as.f, r = 0.0;
        if ((op == OP_DIV || op == OP_MOD) && y == 0.0) {
            value_release(a); value_release(b);
            return vm_raise(vm, sp, SIU_E0502, "division by zero (%g %s %g)", x, opname, y);
        }
        switch (op) {
        case OP_ADD: r = x + y; break;
        case OP_SUB: r = x - y; break;
        case OP_MUL: r = x * y; break;
        case OP_DIV: r = x / y; break;
        case OP_MOD: r = fmod(x, y); break;
        default: break;
        }
        value_release(a); value_release(b);
        return vm_push(vm, fr, v_float(r));
    }

    case OP_NEG: {
        Value a = vm_pop(vm);
        if (a.type == V_INT) {
            int64_t r = 0;
            if (i64_neg_overflow(a.as.i, &r)) {
                value_release(a);
                return vm_raise(vm, sp, SIU_E0511,
                                "integer overflow: -(%lld) exceeds the 64-bit range",
                                (long long)a.as.i);
            }
            value_release(a);
            return vm_push(vm, fr, v_int(r));
        }
        if (a.type == V_FLOAT) {
            double r = -a.as.f;
            value_release(a);
            return vm_push(vm, fr, v_float(r));
        }
        value_release(a);
        return vm_raise(vm, sp, SIU_E0501, "negation supports int or float only, got %s",
                        vtype_name(a.type));
    }

    case OP_NOT: {
        Value a = vm_pop(vm);
        if (a.type != V_BOOL) {
            value_release(a);
            return vm_raise(vm, sp, SIU_E0501, "logical not supports bool only, got %s",
                            vtype_name(a.type));
        }
        bool r = !a.as.b;
        value_release(a);
        return vm_push(vm, fr, v_bool(r));
    }

    case OP_EQ: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        bool r = value_equal(&a, &b);
        value_release(a); value_release(b);
        return vm_push(vm, fr, v_bool(r));
    }
    case OP_NE: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        bool r = !value_equal(&a, &b);
        value_release(a); value_release(b);
        return vm_push(vm, fr, v_bool(r));
    }

    case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        bool r = false;
        bool cmp_ok = true;
        if (a.type == V_INT && b.type == V_INT) {
            int64_t x = a.as.i, y = b.as.i;
            r = op == OP_LT ? x < y : op == OP_LE ? x <= y :
                op == OP_GT ? x > y : x >= y;
        } else if (a.type == V_FLOAT && b.type == V_FLOAT) {
            double x = a.as.f, y = b.as.f;
            r = op == OP_LT ? x < y : op == OP_LE ? x <= y :
                op == OP_GT ? x > y : x >= y;
        } else if (a.type == V_STR && b.type == V_STR) {
            int c = strcmp(a.as.s->data, b.as.s->data);
            r = op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 :
                op == OP_GT ? c > 0 : c >= 0;
        } else {
            cmp_ok = false;
        }
        if (!cmp_ok) {
            Status st = vm_raise(vm, sp, SIU_E0501,
                                 "comparison does not support %s and %s",
                                 vtype_name(a.type), vtype_name(b.type));
            value_release(a); value_release(b);
            return st;
        }
        value_release(a); value_release(b);
        return vm_push(vm, fr, v_bool(r));
    }

    case OP_CONCAT: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        if (a.type != V_STR || b.type != V_STR) {
            Status st = vm_raise(vm, sp, SIU_E0501,
                                 "both sides of string concatenation must be str, got %s and %s",
                                 vtype_name(a.type), vtype_name(b.type));
            diag_help(&vm->err, "concatenate with str(x) .. str(y)");
            value_release(a); value_release(b);
            return st;
        }
        Str *r = str_concat(a.as.s, b.as.s);
        value_release(a); value_release(b);
        if (!r) return vm_internal(vm, "vm-oom", "out of memory");
        return vm_push(vm, fr, v_str_owned(r));
    }

    /* Bitwise ops (docs/05 §1 instructions 42-47, docs/02 §3.6): always interpreted as 64-bit two's complement,
     * never leaning on C's undefined shift behaviour. Stack order matches the existing binary ops: pop b first, then a. */
    case OP_BAND:
    case OP_BOR:
    case OP_BXOR:
    case OP_SHL:
    case OP_SHR: {
        Value b = vm_pop(vm);
        Value a = vm_pop(vm);
        const char *opname =
            op == OP_BAND ? "&" : op == OP_BOR ? "|" :
            op == OP_BXOR ? "^" : op == OP_SHL ? "<<" : ">>";
        if (a.type != V_INT || b.type != V_INT) {
            Status st = vm_raise(vm, sp, SIU_E0501,
                                 "both sides of bitwise %s must be int, got %s and %s",
                                 opname, vtype_name(a.type), vtype_name(b.type));
            diag_help(&vm->err, "convert the operands to integers with int(x)");
            value_release(a); value_release(b);
            return st;
        }
        int64_t x = a.as.i, y = b.as.i, r = 0;
        if (op == OP_BAND)      r = x & y;
        else if (op == OP_BOR)  r = x | y;
        else if (op == OP_BXOR) r = x ^ y;
        else {
            /* SHL / SHR: the shift amount (right operand) must be int in 0..63, otherwise E0520 */
            if (y < 0 || y > 63) {
                Status st = vm_raise(vm, sp, SIU_E0520,
                                     "the shift count must be an int in 0..63 (actual = %lld)",
                                     (long long)y);
                value_release(a); value_release(b);
                return st;
            }
            if (op == OP_SHL) {
                /* Shift a as uint64 by y bits, then truncate back to int64: overflowing high bits are simply dropped, which is well defined and not an error */
                r = (int64_t)((uint64_t)x << (uint64_t)y);
            } else {
                /* Arithmetic right shift: explicit sign extension, equivalent to floor(a / 2^y),
                 * independent of C's implementation-defined behaviour when shifting negatives. When y==0 this is a logical shift by 0, i.e. identity. */
                uint64_t ur = (uint64_t)x >> (uint64_t)y;
                if (x < 0 && y > 0)
                    ur |= UINT64_C(0xFFFFFFFFFFFFFFFF) << (64u - (unsigned)y);
                r = (int64_t)ur;
            }
        }
        value_release(a); value_release(b);
        return vm_push(vm, fr, v_int(r));
    }

    case OP_BNOT: {
        Value a = vm_pop(vm);
        if (a.type != V_INT) {
            Status st = vm_raise(vm, sp, SIU_E0501,
                                 "the operand of bitwise not ~ must be int, got %s",
                                 vtype_name(a.type));
            diag_help(&vm->err, "convert the operand to an integer with int(x)");
            value_release(a);
            return st;
        }
        int64_t r = ~a.as.i;   /* 64-bit two's complement, mathematically equivalent to -a-1 */
        value_release(a);
        return vm_push(vm, fr, v_int(r));
    }

    case OP_JUMP:
        fr->pc += oper;
        return SIU_OK;

    case OP_JUMP_IF_FALSE:
    case OP_JUMP_IF_TRUE: {
        Value c = vm_pop(vm);
        if (c.type != V_BOOL) {
            Status st = vm_raise(vm, sp, SIU_E0510,
                                 "the condition must be bool, got %s", vtype_name(c.type));
            value_release(c);
            return st;
        }
        bool take = (op == OP_JUMP_IF_FALSE) ? !c.as.b : c.as.b;
        value_release(c);
        if (take) fr->pc += oper;
        return SIU_OK;
    }

    case OP_CALL: {
        int n = oper;
        if (n < 0) return vm_internal(vm, "vm-call", "illegal CALL operand");
        if (vm->stack_len < (size_t)n + 1u)
            return vm_internal(vm, "vm-stack-underflow", "not enough stack arguments for CALL");
        Value callee = vm_peek(vm, (size_t)n);
        if (callee.type != V_FN) {
            return vm_raise(vm, sp, SIU_E0505, "%s is not a function and cannot be called",
                            vtype_name(callee.type));
        }
        Closure *cl = callee.as.fn;
        if (cl->native) {
            const NativeEntry *ne = cl->native;
            if (n < ne->min_args || (ne->max_args >= 0 && n > ne->max_args)) {
                return vm_raise(vm, sp, SIU_E0506,
                                "function '%s' expects %d arguments but received %d",
                                ne->name ? ne->name : "?", ne->min_args, n);
            }
            /* Pop the n arguments (in reverse order), then the callee */
            Value *argv = (Value *)siu_malloc(sizeof(Value) * (size_t)(n > 0 ? n : 1));
            if (!argv) return vm_internal(vm, "vm-oom", "out of memory");
            for (int i = n - 1; i >= 0; i--) argv[i] = vm_pop(vm);
            Value callee_v = vm_pop(vm);
            Value ret = v_nil();
            NativeCall nc;
            memset(&nc, 0, sizeof(nc));
            nc.vm = vm; nc.argc = n; nc.argv = argv; nc.ret = &ret;
            nc.span = sp; nc.module = ne->module; nc.name = ne->name;
            nc.call_depth = vm->nframes;
            Status st = ne->fn(&nc);
            /* Native functions only borrow argv: they retain any value they must keep
             * (see push_retained in mod_list.c) and hold no stack reference.
             * The VM therefore releases those n argument references after the call; this code used to only siu_free the argv
             * array and never value_release each argument, so every native call leaked its string/list/map arguments. */
            for (int i = 0; i < n; i++) value_release(argv[i]);
            siu_free(argv);
            value_release(callee_v);
            if (st != SIU_ERR) {
                /* The native function succeeded (SIU_OK) or returned another failure code; on failure the vm already holds a diagnostic */
                Frame *top = vm->nframes > 0 ? &vm->frames[vm->nframes - 1] : NULL;
                Status pst = vm_push(vm, top, ret);
                return pst;
            }
            value_release(ret);
            return SIU_ERR;
        }
        /* Siu closure */
        if (n != cl->proto->arity) {
            return vm_raise(vm, sp, SIU_E0506,
                            "function '%s' expects %d arguments but received %d",
                            cl->proto->name ? cl->proto->name : "?",
                            cl->proto->arity, n);
        }
        Value *argv = (Value *)siu_malloc(sizeof(Value) * (size_t)(n > 0 ? n : 1));
        if (!argv) return vm_internal(vm, "vm-oom", "out of memory");
        for (int i = n - 1; i >= 0; i--) argv[i] = vm_pop(vm);
        Value callee_v = vm_pop(vm);
        Status st = vm_push_frame(vm, cl->proto, cl, sp ? *sp : span_none(),
                                  false, false, NULL, argv, n);
        siu_free(argv);
        value_release(callee_v); /* push_frame already retained one reference */
        return st;
    }

    case OP_RETURN: {
        Value rv = vm_pop(vm);
        return vm_do_return(vm, rv);
    }
    case OP_RETURN_NIL:
    case OP_HALT: {
        Value rv = v_nil();
        return vm_do_return(vm, rv);
    }

    case OP_ITER_NEW: {
        Value it = vm_pop(vm);
        int kind;
        size_t snap;
        if (it.type == V_LIST) { kind = ITER_LIST; snap = it.as.l->len; }
        else if (it.type == V_STR) { kind = ITER_STR; snap = it.as.s->len_cp; }
        else if (it.type == V_MAP) { kind = ITER_MAP; snap = map_len(it.as.m); }
        else {
            Status st = vm_raise(vm, sp, SIU_E0513, "%s cannot be iterated by for",
                                 vtype_name(it.type));
            value_release(it);
            return st;
        }
        List *il = list_new();
        if (!il) { value_release(it); return vm_internal(vm, "vm-oom", "out of memory"); }
        list_push(il, v_int((int64_t)kind));
        list_push(il, it); /* takes over it */
        list_push(il, v_int(0));
        list_push(il, v_int((int64_t)snap));
        return vm_push(vm, fr, v_list(il));
    }

    case OP_ITER_NEXT: {
        Value iter = vm_pop(vm);
        if (iter.type != V_LIST || iter.as.l->len != 4) {
            value_release(iter);
            return vm_internal(vm, "vm-iter", "iterator structure is corrupted");
        }
        List *il = iter.as.l;
        int kind = (int)il->items[0].as.i;
        size_t idx = (size_t)il->items[2].as.i;
        size_t snap = (size_t)il->items[3].as.i;
        if (idx >= snap) {
            value_release(iter);
            fr->pc += oper;
            return SIU_OK;
        }
        Value val = v_nil();
        if (kind == ITER_LIST) {
            val = il->items[1].as.l->items[idx];
            value_retain(val);
        } else if (kind == ITER_STR) {
            Str *s = il->items[1].as.s;
            size_t boff = utf8_byte_of_cp(s->data, s->len_bytes, idx);
            uint32_t ch = 0; size_t nxt = 0;
            if (!utf8_decode_at(s->data, s->len_bytes, boff, &ch, &nxt)) {
                value_release(iter);
                return vm_internal(vm, "vm-utf8", "string code point decoding failed");
            }
            char *cbuf = utf8_encode_cp(ch, NULL);
            if (!cbuf) { value_release(iter); return vm_internal(vm, "vm-oom", "out of memory"); }
            val = v_str(cbuf);
            siu_free(cbuf);
            if (val.type == V_NIL) { value_release(iter); return vm_internal(vm, "vm-oom", "out of memory"); }
        } else {
            /* map: yield the key (insertion order) */
            const char *k = map_key_at(il->items[1].as.m, idx);
            if (!k) {
                value_release(iter);
                /* The snapshot and the live map disagree: treat it as the end */
                fr->pc += oper;
                return SIU_OK;
            }
            val = v_str(k);
            if (val.type == V_NIL) { value_release(iter); return vm_internal(vm, "vm-oom", "out of memory"); }
        }
        /* Advance the index */
        Value old = il->items[2];
        il->items[2] = v_int((int64_t)idx + 1);
        value_release(old);
        /* Push the iterator back */
        Status st = vm_push(vm, fr, iter); /* takes over iter */
        if (st != SIU_OK) { value_release(val); return st; }
        return vm_push(vm, fr, val);
    }

    case OP_IMPORT: {
        if (oper < 0 || oper >= p->nconsts || p->consts[oper].type != V_STR)
            return vm_internal(vm, "vm-import-key", "illegal import module-name constant");
        const char *name = p->consts[oper].as.s->data;
        int found = -1;
        for (int i = 0; i < prog->nmodules; i++) {
            if (module_path_matches(prog->modules[i].path, name) ||
                strcmp(prog->modules[i].name, name) == 0) { found = i; break; }
        }
        if (found >= 0) {
            ModuleDesc *md = &prog->modules[found];
            Value cached;
            if (map_get(vm->module_cache, md->path, &cached))
                return vm_push(vm, fr, cached); /* retained */
            /* First execution: push the module root frame; its return value is the Module (already cached) */
            return vm_push_frame(vm, &prog->protos[md->proto], NULL,
                                 sp ? *sp : span_none(), true, true, md, NULL, 0);
        }
        if (stdlib_module_exists(name)) {
            Value cached;
            if (map_get(vm->module_cache, name, &cached))
                return vm_push(vm, fr, cached);
            Map *exports = map_new();
            if (!exports) return vm_internal(vm, "vm-oom", "out of memory");
            size_t total = stdlib_count();
            const NativeEntry *entries = stdlib_entries();
            bool ok = true;
            for (size_t i = 0; i < total; i++) {
                if (strcmp(entries[i].module, name) == 0) {
                    Closure *cl = closure_new_native(&entries[i]);
                    if (!cl) { ok = false; break; }
                    if (!map_set(exports, entries[i].name, v_closure(cl))) {
                        closure_release(cl); ok = false; break;
                    }
                }
            }
            if (!ok) { map_release(exports); return vm_internal(vm, "vm-oom", "out of memory"); }
            Module *mod = module_new(name, exports);
            if (!mod) { map_release(exports); return vm_internal(vm, "vm-oom", "out of memory"); }
            Value mv = v_module(mod);
            value_retain(mv); /* one reference for the cache, one for the call stack */
            if (!map_set(vm->module_cache, name, mv)) {
                /* When map_set fails it has already released the value passed in; only the local reference is left */
                value_release(mv);
                return vm_internal(vm, "vm-oom", "out of memory");
            }
            return vm_push(vm, fr, mv);
        }
        return vm_raise(vm, sp, SIU_E0804, "module '%s' not found", name);
    }

    case OP_CHECK_BOOL: {
        Value c = vm_peek(vm, 0);
        if (c.type != V_BOOL) {
            Status st = vm_raise(vm, sp, SIU_E0510,
                                 "the condition must be bool, got %s", vtype_name(c.type));
            diag_help(&vm->err, "write == true / != nil to make the result an explicit bool");
            return st;
        }
        return SIU_OK;
    }

    default: {
        char msg[128];
        snprintf(msg, sizeof(msg), "illegal opcode %d", op);
        return vm_internal(vm, "vm-bad-opcode", "%s", msg);
    }
    }
}

/* ------------------------------------------------------------------ */
/* Main loop                                                           */
/* ------------------------------------------------------------------ */
static Status vm_loop(VM *vm, int stop_depth)
{
    for (;;) {
        if (vm->exited) return SIU_OK;
        if (vm->nframes <= stop_depth) return SIU_OK;
        Frame *fr = &vm->frames[vm->nframes - 1];
        Proto *p = fr->proto;
        if (fr->pc < 0 || fr->pc >= p->ncode) {
            return vm_internal(vm, "vm-pc-oob", "program counter is outside the function's instruction range");
        }
        Insn ins = p->code[fr->pc];
        fr->pc++;
        /* Count every fetched instruction in one place. It must cover all control-flow instructions:
         * JUMP/JUMP_IF_FALSE/JUMP_IF_TRUE/ITER_NEXT/CALL/RETURN/RETURN_NIL/
         * NEWCELL and the rest all fetch through the same vm_loop, so none is missed; --max-steps=0 means unlimited.
         * The count happens before dispatch so the step is recorded even if an instruction itself misbehaves. */
        if (vm->step_limit > 0 && ++vm->steps > vm->step_limit) {
            const Span *sp = vm_ispan(vm, &ins);
            vm_raise(vm, sp, SIU_E0519, "execution exceeded the step limit %lld",
                     (long long)vm->step_limit);
            vm_attach_trace(vm, false);
            return SIU_ERR;
        }
        Status st = vm_dispatch(vm, fr, &ins);
        if (st != SIU_OK) {
            const Span *sp = vm_ispan(vm, &ins);
            if (sp) diag_primary(&vm->err, *sp, NULL);
            vm_attach_trace(vm, vm->err.phase == PH_INTERNAL);
            return SIU_ERR;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public interface                                                    */
/* ------------------------------------------------------------------ */
VM *vm_new(Program *prog, int64_t step_limit, bool trace_mode)
{
    VM *vm = siu_calloc(1, sizeof(VM));
    if (!vm) return NULL;
    vm->prog = prog;
    vm->step_limit = step_limit;
    vm->trace_mode = trace_mode;
    vm->module_cache = map_new();
    if (!vm->module_cache) { siu_free(vm); return NULL; }
    for (int i = 0; i < VM_BUILTIN_N; i++) {
        const NativeEntry *e = stdlib_builtin(i);
        vm->builtins[i] = e ? closure_new_native(e) : NULL;
    }
    return vm;
}

void vm_free(VM *vm)
{
    if (!vm) return;
    for (int i = vm->nframes - 1; i >= 0; i--)
        vm_free_frame(&vm->frames[i]);
    siu_free(vm->frames);
    /* Drain the value stack */
    for (size_t i = 0; i < vm->stack_len; i++)
        value_release(vm->stack[i]);
    siu_free(vm->stack);
    if (vm->module_cache) map_release(vm->module_cache);
    for (int i = 0; i < VM_BUILTIN_N; i++)
        if (vm->builtins[i]) closure_release(vm->builtins[i]);
    vm_clear_error(vm);
    siu_free(vm);
}

Status vm_run(VM *vm, Value *result)
{
    int mod_idx = program_entry_module(vm->prog);
    if (mod_idx < 0) {
        vm_internal(vm, "vm-no-entry", "the program has no entry module");
        return SIU_ERR;
    }
    ModuleDesc *md = &vm->prog->modules[mod_idx];
    Status st = vm_push_frame(vm, &vm->prog->protos[md->proto], NULL,
                              span_none(), true, false, md, NULL, 0);
    if (st != SIU_OK) return SIU_ERR;
    int stop = vm->nframes - 1; /* stop as soon as the entry frame returns */
    st = vm_loop(vm, stop);
    if (st != SIU_OK) return SIU_ERR;
    if (result) {
        if (vm->stack_len > 0)
            *result = vm_pop(vm);
        else
            *result = v_nil();
    }
    return SIU_OK;
}

Status vm_run_module(VM *vm, int module_index, Value *out)
{
    if (module_index < 0 || module_index >= vm->prog->nmodules) {
        vm_internal(vm, "vm-mod-oob", "module index out of bounds");
        return SIU_ERR;
    }
    ModuleDesc *md = &vm->prog->modules[module_index];
    Value cached;
    if (map_get(vm->module_cache, md->path, &cached)) {
        *out = cached;
        return SIU_OK;
    }
    Status st = vm_push_frame(vm, &vm->prog->protos[md->proto], NULL,
                              span_none(), true, true, md, NULL, 0);
    if (st != SIU_OK) return SIU_ERR;
    int stop = vm->nframes - 1;
    st = vm_loop(vm, stop);
    if (st != SIU_OK) return SIU_ERR;
    if (vm->stack_len > 0) *out = vm_pop(vm);
    else *out = v_nil();
    return SIU_OK;
}

Status vm_call_value(VM *vm, Value fn, int argc, const Value *argv,
                     const Span *call_span, Value *out)
{
    if (fn.type != V_FN) {
        vm_raise(vm, call_span, SIU_E0505, "%s is not a function and cannot be called",
                 vtype_name(fn.type));
        return SIU_ERR;
    }
    Closure *cl = fn.as.fn;
    if (cl->native) {
        const NativeEntry *ne = cl->native;
        if (argc < ne->min_args || (ne->max_args >= 0 && argc > ne->max_args)) {
            vm_raise(vm, call_span, SIU_E0506,
                     "function '%s' expects %d arguments but received %d",
                     ne->name ? ne->name : "?", ne->min_args, argc);
            return SIU_ERR;
        }
        Value ret = v_nil();
        NativeCall nc;
        memset(&nc, 0, sizeof(nc));
        nc.vm = vm; nc.argc = argc; nc.argv = argv; nc.ret = &ret;
        nc.span = call_span; nc.module = ne->module; nc.name = ne->name;
        nc.call_depth = vm->nframes;
        Status st = ne->fn(&nc);
        if (st != SIU_OK) { value_release(ret); return SIU_ERR; }
        *out = ret;
        return SIU_OK;
    }
    if (argc != cl->proto->arity) {
        vm_raise(vm, call_span, SIU_E0506,
                 "function '%s' expects %d arguments but received %d",
                 cl->proto->name ? cl->proto->name : "?", cl->proto->arity, argc);
        return SIU_ERR;
    }
    Span cs = call_span ? *call_span : span_none();
    Status st = vm_push_frame(vm, cl->proto, cl, cs, false, false, NULL, argv, argc);
    if (st != SIU_OK) return SIU_ERR;
    int stop = vm->nframes - 1;
    st = vm_loop(vm, stop);
    if (st != SIU_OK) return SIU_ERR;
    if (vm->stack_len > 0) *out = vm_pop(vm);
    else *out = v_nil();
    return SIU_OK;
}

const Span *vm_current_span(const VM *vm)
{
    if (!vm || vm->nframes <= 0) return NULL;
    const Frame *fr = &vm->frames[vm->nframes - 1];
    if (fr->pc < 0 || fr->pc >= fr->proto->ncode) return NULL;
    return vm->prog ? vm_ispan((VM *)vm, &fr->proto->code[fr->pc]) : NULL;
}

void vm_set_argv(VM *vm, int argc, char **argv) { vm->argc = argc; vm->argv = argv; }
int  vm_argc(const VM *vm) { return vm->argc; }
char **vm_argv(VM *vm) { return vm->argv; }
Program *vm_program(VM *vm) { return vm->prog; }

void vm_set_sources(VM *vm, SourceSet *sources) { vm->sources = sources; }

bool vm_span_text(VM *vm, const Span *span, char *buf, size_t cap)
{
    if (!buf || cap == 0 || !span || !span_valid(*span)) return false;
    if (!vm->sources) return false;
    const char *text = ss_text(vm->sources, span->file);
    if (!text) return false;
    int line = span->line;
    if (line < 1) return false;
    const char *p = text;
    int cur = 1;
    while (*p && cur < line) { if (*p == '\n') cur++; p++; }
    if (cur != line) return false;
    size_t i = 0;
    while (*p && *p != '\n' && *p != '\r' && i + 1 < cap) buf[i++] = *p++;
    buf[i] = '\0';
    return true;
}

void vm_set_no_warn(VM *vm, bool value) { vm->no_warn = value; }
bool vm_no_warn(const VM *vm) { return vm->no_warn; }
void vm_add_suppressed_warning(VM *vm, int n) { vm->suppressed += n; }
int  vm_suppressed_warnings(const VM *vm) { return vm->suppressed; }

void vm_signal_exit(VM *vm, int code) { vm->exited = true; vm->exit_code = code; }
bool vm_exited(const VM *vm) { return vm->exited; }
int  vm_exit_code(const VM *vm) { return vm->exit_code; }
