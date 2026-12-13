/* Siu value model: constructors, reference counting, deep comparison,
 * type names, stringification (docs/07 section 3/6).
 * Ownership: v_*_owned / v_list / v_map / v_closure / v_module take over the
 * passed object (rc=1). A container holds one reference per element; when an
 * element is taken out it is already retained, and the caller releases it.
 */
#include "value.h"
#include "common.h"
#include "utf8.h"
#include "strbuf.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <ctype.h>

/* ================= Constructors ================= */

Value v_nil(void)        { Value v; v.type = V_NIL;   v.as.i = 0;        return v; }
Value v_bool(bool b)     { Value v; v.type = V_BOOL;  v.as.b = b;        return v; }
Value v_int(int64_t i)   { Value v; v.type = V_INT;   v.as.i = i;        return v; }
Value v_float(double f)  { Value v; v.type = V_FLOAT; v.as.f = f;        return v; }
Value v_str_owned(Str *s){ Value v; v.type = V_STR;   v.as.s = s;        return v; }
Value v_list(List *l)    { Value v; v.type = V_LIST;  v.as.l = l;        return v; }
Value v_map(Map *m)      { Value v; v.type = V_MAP;   v.as.m = m;        return v; }
Value v_closure(Closure *fn) { Value v; v.type = V_FN; v.as.fn = fn;     return v; }
Value v_module(Module *mod)  { Value v; v.type = V_MODULE; v.as.mod = mod; return v; }

Value v_str(const char *cstr) {
    Str *s = str_from_cstr(cstr ? cstr : "");
    Value v;
    if (s == NULL) {
        v.type = V_NIL;
        v.as.s = NULL;
        return v;
    }
    v.type = V_STR;
    v.as.s = s;
    return v;
}

/* ================= Str ================= */

Str *str_new(const char *bytes, size_t len_bytes) {
    Str *s = (Str *)siu_malloc(sizeof(Str));
    if (s == NULL) {
        return NULL;
    }
    char *data = (char *)siu_malloc(len_bytes + 1);
    if (data == NULL) {
        siu_free(s);
        return NULL;
    }
    if (len_bytes > 0) {
        memcpy(data, bytes, len_bytes);
    }
    data[len_bytes] = '\0';
    s->rc = 1;
    s->len_bytes = len_bytes;
    s->len_cp = utf8_count_cp(data, len_bytes);
    s->data = data;
    return s;
}

Str *str_from_cstr(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    return str_new(s, strlen(s));
}

Str *str_concat(const Str *a, const Str *b) {
    if (a == NULL || b == NULL) {
        return NULL;
    }
    size_t n = a->len_bytes + b->len_bytes;
    Str *s = (Str *)siu_malloc(sizeof(Str));
    if (s == NULL) {
        return NULL;
    }
    char *data = (char *)siu_malloc(n + 1);
    if (data == NULL) {
        siu_free(s);
        return NULL;
    }
    memcpy(data, a->data, a->len_bytes);
    memcpy(data + a->len_bytes, b->data, b->len_bytes);
    data[n] = '\0';
    s->rc = 1;
    s->len_bytes = n;
    s->len_cp = a->len_cp + b->len_cp;
    s->data = data;
    return s;
}

bool str_equals_cstr(const Str *s, const char *cstr) {
    if (s == NULL || cstr == NULL) {
        return false;
    }
    if (s->len_bytes != strlen(cstr)) {
        return false;
    }
    return memcmp(s->data, cstr, s->len_bytes) == 0;
}

bool str_equals(const Str *a, const Str *b) {
    if (a == b) {
        return true;
    }
    if (a == NULL || b == NULL) {
        return false;
    }
    if (a->len_bytes != b->len_bytes) {
        return false;
    }
    return memcmp(a->data, b->data, a->len_bytes) == 0;
}

/* ================= List ================= */

List *list_new(void) {
    return list_new_cap(0);
}

List *list_new_cap(size_t cap) {
    List *l = (List *)siu_malloc(sizeof(List));
    if (l == NULL) {
        return NULL;
    }
    l->rc = 1;
    l->len = 0;
    l->cap = cap;
    l->items = NULL;
    if (cap > 0) {
        l->items = (Value *)siu_malloc(cap * sizeof(Value));
        if (l->items == NULL) {
            siu_free(l);
            return NULL;
        }
    }
    return l;
}

void list_retain(List *l) {
    if (l != NULL) {
        l->rc++;
    }
}

void list_release(List *l) {
    if (l == NULL) {
        return;
    }
    l->rc--;
    if (l->rc > 0) {
        return;
    }
    for (size_t i = 0; i < l->len; i++) {
        value_release(l->items[i]);
    }
    siu_free(l->items);
    siu_free(l);
}

bool list_push(List *l, Value v) {
    if (l->len == l->cap) {
        size_t ncap = l->cap == 0 ? 4 : l->cap + l->cap / 2; /* 1.5x */
        if (ncap < l->cap) {
            return false;
        }
        Value *ni = (Value *)siu_realloc(l->items, ncap * sizeof(Value));
        if (ni == NULL) {
            return false;
        }
        l->items = ni;
        l->cap = ncap;
    }
    l->items[l->len++] = v;
    return true;
}

bool list_insert(List *l, size_t idx, Value v) {
    if (idx > l->len) {
        return false;
    }
    if (l->len == l->cap) {
        size_t ncap = l->cap == 0 ? 4 : l->cap + l->cap / 2;
        if (ncap < l->cap) {
            return false;
        }
        Value *ni = (Value *)siu_realloc(l->items, ncap * sizeof(Value));
        if (ni == NULL) {
            return false;
        }
        l->items = ni;
        l->cap = ncap;
    }
    for (size_t i = l->len; i > idx; i--) {
        l->items[i] = l->items[i - 1];
    }
    l->items[idx] = v;
    l->len++;
    return true;
}

Value list_remove_at(List *l, size_t idx) {
    /* Out of range is the caller's responsibility; return nil defensively here */
    if (idx >= l->len) {
        return v_nil();
    }
    Value out = l->items[idx]; /* reference transferred to the caller */
    for (size_t i = idx + 1; i < l->len; i++) {
        l->items[i - 1] = l->items[i];
    }
    l->len--;
    return out;
}

void list_clear(List *l) {
    if (l == NULL) {
        return;
    }
    for (size_t i = 0; i < l->len; i++) {
        value_release(l->items[i]);
    }
    l->len = 0;
}

/* ================= Closure / Module ================= */

Closure *closure_new(Proto *proto, int nupvals) {
    Closure *fn = (Closure *)siu_malloc(sizeof(Closure));
    if (fn == NULL) {
        return NULL;
    }
    fn->rc = 1;
    fn->proto = proto;
    fn->nupvals = nupvals;
    fn->native = NULL;
    fn->upvals = NULL;
    if (nupvals > 0) {
        fn->upvals = (Cell **)siu_calloc((size_t)nupvals, sizeof(Cell *));
        if (fn->upvals == NULL) {
            siu_free(fn);
            return NULL;
        }
    }
    return fn;
}

Closure *closure_new_native(const struct NativeEntry *entry) {
    if (entry == NULL) {
        return NULL;
    }
    Closure *fn = (Closure *)siu_malloc(sizeof(Closure));
    if (fn == NULL) {
        return NULL;
    }
    fn->rc = 1;
    fn->proto = NULL;      /* proto is NULL for native functions */
    fn->upvals = NULL;
    fn->nupvals = 0;
    fn->native = entry;
    return fn;
}

void closure_release(Closure *fn) {
    if (fn == NULL) {
        return;
    }
    fn->rc--;
    if (fn->rc > 0) {
        return;
    }
    for (int i = 0; i < fn->nupvals; i++) {
        Cell *c = fn->upvals[i];
        if (c != NULL) {
            c->rc--;
            if (c->rc <= 0) {
                value_release(c->v);
                siu_free(c);
            }
        }
    }
    siu_free(fn->upvals);
    siu_free(fn);
}

Module *module_new(const char *name, Map *exports) {
    Module *m = (Module *)siu_malloc(sizeof(Module));
    if (m == NULL) {
        map_release(exports);
        return NULL;
    }
    m->rc = 1;
    m->name = siu_strdup(name ? name : "");
    if (m->name == NULL) {
        map_release(exports);
        siu_free(m);
        return NULL;
    }
    m->exports = exports;
    return m;
}

/* ================= Lifecycle ================= */

void value_retain(Value v) {
    switch (v.type) {
        case V_STR:    if (v.as.s)    v.as.s->rc++;    break;
        case V_LIST:   if (v.as.l)    v.as.l->rc++;    break;
        case V_MAP:    if (v.as.m)    map_retain(v.as.m); break;
        case V_FN:     if (v.as.fn)   v.as.fn->rc++;   break;
        case V_MODULE: if (v.as.mod)  v.as.mod->rc++;  break;
        default: break;
    }
}

void value_release(Value v) {
    switch (v.type) {
        case V_STR:
            if (v.as.s) {
                v.as.s->rc--;
                if (v.as.s->rc <= 0) {
                    siu_free(v.as.s->data);
                    siu_free(v.as.s);
                }
            }
            break;
        case V_LIST:
            list_release(v.as.l);
            break;
        case V_MAP:
            map_release(v.as.m);
            break;
        case V_FN:
            closure_release(v.as.fn);
            break;
        case V_MODULE:
            if (v.as.mod) {
                v.as.mod->rc--;
                if (v.as.mod->rc <= 0) {
                    siu_free(v.as.mod->name);
                    map_release(v.as.mod->exports);
                    siu_free(v.as.mod);
                }
            }
            break;
        default:
            break;
    }
}

/* ================= Types and numbers ================= */

const char *vtype_name(VType t) {
    switch (t) {
        case V_NIL:    return "nil";
        case V_BOOL:   return "bool";
        case V_INT:    return "int";
        case V_FLOAT:  return "float";
        case V_STR:    return "str";
        case V_LIST:   return "list";
        case V_MAP:    return "map";
        case V_FN:     return "fn";
        case V_MODULE: return "module";
    }
    return "?";
}

bool value_is_number(const Value *v) {
    return v->type == V_INT || v->type == V_FLOAT;
}

double value_as_double(const Value *v) {
    if (v->type == V_INT) {
        return (double)v->as.i;
    }
    return v->as.f;
}

/* ================= Shortest round-trip float ================= */

static char *format_float(double f) {
    if (isnan(f)) {
        return siu_strdup("nan");
    }
    if (isinf(f)) {
        return siu_strdup(f < 0 ? "-inf" : "inf");
    }
    if (f == 0.0) {
        return siu_strdup(signbit(f) ? "-0.0" : "0.0");
    }
    for (int p = 1; p <= 17; p++) {
        char fmt[16];
        snprintf(fmt, sizeof fmt, "%%.%dg", p);
        char buf[64];
        snprintf(buf, sizeof buf, fmt, f);
        char *end = NULL;
        double back = strtod(buf, &end);
        if (memcmp(&back, &f, sizeof(double)) == 0) {
            bool hasdot = strchr(buf, '.') || strchr(buf, 'e') || strchr(buf, 'E');
            char out[80];
            snprintf(out, sizeof out, hasdot ? "%s" : "%s.0", buf);
            return siu_strdup(out);
        }
    }
    char buf[64];
    snprintf(buf, sizeof buf, "%.17g", f);
    bool hasdot = strchr(buf, '.') || strchr(buf, 'e') || strchr(buf, 'E');
    char out[80];
    snprintf(out, sizeof out, hasdot ? "%s" : "%s.0", buf);
    return siu_strdup(out);
}

/* ================= Display helpers ================= */

static bool is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}
static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static bool is_valid_ident(const char *s) {
    if (s == NULL || !is_ident_start(*s)) {
        return false;
    }
    for (const char *p = s; *p; p++) {
        if (!is_ident_char(*p)) {
            return false;
        }
    }
    return true;
}

/* Append a double-quoted, escaped string literal */
static void append_quoted(StrBuf *sb, const char *s) {
    sb_appendc(sb, '"');
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"':  sb_append(sb, "\\\""); break;
            case '\\': sb_append(sb, "\\\\"); break;
            case '\n': sb_append(sb, "\\n");  break;
            case '\t': sb_append(sb, "\\t");  break;
            case '\r': sb_append(sb, "\\r");  break;
            default:
                if (c < 0x20) {
                    sb_appendf(sb, "\\u%04x", (unsigned)c);
                } else {
                    sb_appendc(sb, (char)c);
                }
        }
    }
    sb_appendc(sb, '"');
}

/* Map key display: valid identifiers are unquoted; otherwise quoted and escaped */
static void append_key(StrBuf *sb, const char *k) {
    if (is_valid_ident(k)) {
        sb_append(sb, k);
    } else {
        append_quoted(sb, k ? k : "");
    }
}

static void to_str_into(StrBuf *sb, const Value *v);

static void to_str_into(StrBuf *sb, const Value *v) {
    switch (v->type) {
        case V_NIL:  sb_append(sb, "nil"); break;
        case V_BOOL: sb_append(sb, v->as.b ? "true" : "false"); break;
        case V_INT:  sb_appendf(sb, "%lld", (long long)v->as.i); break;
        case V_FLOAT: {
            char *s = format_float(v->as.f);
            sb_append(sb, s);
            siu_free(s);
            break;
        }
        case V_STR: sb_append(sb, v->as.s ? v->as.s->data : ""); break;
        case V_LIST: {
            List *l = v->as.l;
            sb_appendc(sb, '[');
            for (size_t i = 0; i < l->len; i++) {
                if (i) sb_append(sb, ", ");
                to_str_into(sb, &l->items[i]);
            }
            sb_appendc(sb, ']');
            break;
        }
        case V_MAP: {
            Map *m = v->as.m;
            size_t n = map_len(m);
            sb_appendc(sb, '{');
            for (size_t i = 0; i < n; i++) {
                if (i) sb_append(sb, ", ");
                append_key(sb, map_key_at(m, i));
                sb_append(sb, ": ");
                to_str_into(sb, map_val_at(m, i));
            }
            sb_appendc(sb, '}');
            break;
        }
        case V_FN:     sb_append(sb, "<fn>"); break;
        case V_MODULE: sb_append(sb, "<module>"); break;
    }
}

static void inspect_into(StrBuf *sb, const Value *v);

static void inspect_into(StrBuf *sb, const Value *v) {
    switch (v->type) {
        case V_STR:
            append_quoted(sb, v->as.s ? v->as.s->data : "");
            break;
        case V_LIST: {
            List *l = v->as.l;
            sb_appendc(sb, '[');
            for (size_t i = 0; i < l->len; i++) {
                if (i) sb_append(sb, ", ");
                inspect_into(sb, &l->items[i]);
            }
            sb_appendc(sb, ']');
            break;
        }
        case V_MAP: {
            Map *m = v->as.m;
            size_t n = map_len(m);
            sb_appendc(sb, '{');
            for (size_t i = 0; i < n; i++) {
                if (i) sb_append(sb, ", ");
                append_key(sb, map_key_at(m, i));
                sb_append(sb, ": ");
                inspect_into(sb, map_val_at(m, i));
            }
            sb_appendc(sb, '}');
            break;
        }
        default:
            to_str_into(sb, v);
            break;
    }
}

static char *finish_strbuf(StrBuf *sb) {
    char *r = sb_take(sb);
    if (r == NULL) {
        return siu_strdup("");
    }
    return r;
}

char *value_to_str(const Value *v) {
    StrBuf sb;
    sb_init(&sb);
    to_str_into(&sb, v);
    return finish_strbuf(&sb);
}

char *value_inspect(const Value *v) {
    StrBuf sb;
    sb_init(&sb);
    inspect_into(&sb, v);
    return finish_strbuf(&sb);
}

/* ================= Deep comparison ================= */

bool value_equal(const Value *a, const Value *b) {
    if (a->type == V_INT && b->type == V_FLOAT) {
        return value_as_double(a) == value_as_double(b);
    }
    if (a->type == V_FLOAT && b->type == V_INT) {
        return value_as_double(a) == value_as_double(b);
    }
    if (a->type != b->type) {
        return false; /* cross-type non-numeric -> false, no error */
    }
    switch (a->type) {
        case V_NIL:   return true;
        case V_BOOL:  return a->as.b == b->as.b;
        case V_INT:   return a->as.i == b->as.i;
        case V_FLOAT: return a->as.f == b->as.f;
        case V_STR:   return str_equals(a->as.s, b->as.s);
        case V_LIST: {
            List *l = a->as.l, *r = b->as.l;
            if (l->len != r->len) {
                return false;
            }
            for (size_t i = 0; i < l->len; i++) {
                if (!value_equal(&l->items[i], &r->items[i])) {
                    return false;
                }
            }
            return true;
        }
        case V_MAP: {
            Map *m = a->as.m, *n = b->as.m;
            if (map_len(m) != map_len(n)) {
                return false;
            }
            size_t cnt = map_len(m);
            for (size_t i = 0; i < cnt; i++) {
                const char *k = map_key_at(m, i);
                Value *mv = map_val_at(m, i);
                Value nv;
                if (!map_get(n, k, &nv)) {
                    return false;
                }
                bool eq = value_equal(mv, &nv);
                value_release(nv);
                if (!eq) {
                    return false;
                }
            }
            return true;
        }
        case V_FN:     return a->as.fn == b->as.fn;
        case V_MODULE: return a->as.mod == b->as.mod;
    }
    return false;
}
