/* Siu standard library re module (docs/04 lines 125-128)
 * Built-in regex engine: pattern -> instruction sequence -> explicit stack backtracking execution.
 * All lengths/indexes are Unicode code points; no third-party libraries; C recursion appears only in the pattern compilation phase (nesting limit 64).
 */
#include "stdlib.h"
#include "value.h"
#include "errors.h"
#include "common.h"
#include "utf8.h"
#include "strbuf.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define RE_MAX_GROUPS     9
#define RE_MAX_PROG       16384
#define RE_MAX_NODES      4096
#define RE_MAX_CLASSES    128
#define RE_MAX_RANGES     32
#define RE_MAX_PATTERN_CP 1024
#define RE_MAX_NEST       64
#define RE_MAX_STEPS      1000000
#define RE_MAX_STATES     (1 << 20)

typedef struct {
    int      nr;
    uint32_t lo[RE_MAX_RANGES];
    uint32_t hi[RE_MAX_RANGES];
    bool     neg;
} Class;

typedef struct {
    int      op;
    int      a;
    int      b;
    uint32_t ch;
    int      cls;
    int      gid;
} Inst;

enum { I_CHAR = 0, I_ANY, I_CLASS, I_BOL, I_EOL, I_SAVE, I_BACKREF, I_SPLIT, I_JMP, I_MATCH };

typedef struct Node Node;
struct Node {
    int      op;
    uint32_t ch;
    int      cls;
    int      gid;
    int      min;
    int      max;   /* -1 = no limit */
    Node    *x;
    Node    *y;
};

enum { N_EMPTY = 0, N_CHAR, N_ANY, N_CLASS, N_BOL, N_EOL, N_GROUP, N_CAT, N_ALT, N_REP, N_BACKREF };

typedef struct {
    Inst     prog[RE_MAX_PROG];
    int      plen;
    Node     nodes[RE_MAX_NODES];
    int      nn;
    Class    classes[RE_MAX_CLASSES];
    int      ncl;
    int      ngroups;
    uint32_t pcp[RE_MAX_PATTERN_CP];
    int      pn;
    int      pos;
    char     err[256];
    int      errpos;
    bool     bad;
} Ctx;

typedef struct {
    int pc;
    int sp;
    int cap[2 * (RE_MAX_GROUPS + 1)];
} BT;

/* ---------------- Basic helpers ---------------- */

static uint32_t peek(const Ctx *x) {
    return (x->pos >= 0 && x->pos < x->pn) ? x->pcp[x->pos] : 0;
}

static void rerr(Ctx *x, int pos, const char *msg) {
    if (x->bad) return;
    x->bad = true;
    x->errpos = pos;
    snprintf(x->err, sizeof x->err, "%s", msg);
}

static Node *new_node(Ctx *x, int op) {
    Node *n;
    if (x->nn >= RE_MAX_NODES) {
        rerr(x, x->pos, "Regex too complex: too many nodes");
        return NULL;
    }
    n = &x->nodes[x->nn++];
    memset(n, 0, sizeof *n);
    n->op = op;
    n->min = 1;
    n->max = 1;
    return n;
}

static int emit(Ctx *x, int op) {
    int idx;
    if (x->plen >= RE_MAX_PROG) {
        rerr(x, x->pos, "Regex too complex: too many instructions");
        return -1;
    }
    idx = x->plen++;
    memset(&x->prog[idx], 0, sizeof(Inst));
    x->prog[idx].op = op;
    return idx;
}

/* ---------------- Character classes ---------------- */

static void cls_add(Class *c, uint32_t lo, uint32_t hi) {
    if (c->nr >= RE_MAX_RANGES) return;
    c->lo[c->nr] = lo;
    c->hi[c->nr] = hi;
    c->nr++;
}

static void cls_add_digit(Class *c) { cls_add(c, '0', '9'); }
static void cls_add_word(Class *c) {
    cls_add(c, 'A', 'Z');
    cls_add(c, 'a', 'z');
    cls_add(c, '0', '9');
    cls_add(c, '_', '_');
}
static void cls_add_space(Class *c) {
    cls_add(c, ' ', ' ');
    cls_add(c, '\t', '\t');
    cls_add(c, '\n', '\n');
    cls_add(c, '\r', '\r');
    cls_add(c, '\f', '\f');
    cls_add(c, '\v', '\v');
}

static bool cls_match(const Class *c, uint32_t cp) {
    bool in = false;
    int i;
    for (i = 0; i < c->nr; i++) {
        if (cp >= c->lo[i] && cp <= c->hi[i]) { in = true; break; }
    }
    return c->neg ? !in : in;
}

/* Escape character -> code point; set escapes such as \d are handled by the caller */
static uint32_t esc_cp(uint32_t e) {
    if (e == 'n') return '\n';
    if (e == 't') return '\t';
    if (e == 'r') return '\r';
    if (e == 'f') return '\f';
    if (e == 'v') return '\v';
    if (e == '0') return 0;
    return e;
}

/* ---------------- Pattern parsing ---------------- */

static Node *p_alt(Ctx *x, int depth);
static Node *p_cat(Ctx *x, int depth);
static Node *p_rep(Ctx *x, int depth);

static int parse_class(Ctx *x, int depth) {
    int idx;
    Class *c;
    bool closed = false;
    bool first = true;
    (void)depth;

    if (x->ncl >= RE_MAX_CLASSES) {
        rerr(x, x->pos, "Regex too complex: too many character classes");
        return -1;
    }
    idx = x->ncl++;
    c = &x->classes[idx];
    memset(c, 0, sizeof *c);

    x->pos++; /* '[' */
    if (peek(x) == '^') { c->neg = true; x->pos++; }

    while (x->pos < x->pn && !x->bad) {
        uint32_t a = 0, b;
        bool have_a = false;

        if (peek(x) == ']' && !first) { x->pos++; closed = true; break; }
        first = false;

        if (peek(x) == '\\') {
            uint32_t e;
            x->pos++;
            e = peek(x);
            if (e == 0) { rerr(x, x->pos, "Character class ends with a backslash"); return -1; }
            x->pos++;
            if (e == 'd') { cls_add_digit(c); continue; }
            if (e == 'D') { cls_add_digit(c); continue; }
            if (e == 'w') { cls_add_word(c); continue; }
            if (e == 'W') { cls_add_word(c); continue; }
            if (e == 's') { cls_add_space(c); continue; }
            if (e == 'S') { cls_add_space(c); continue; }
            if (e == 'p' || e == 'P') {
                rerr(x, x->pos, "Unicode property class \\p is not supported");
                return -1;
            }
            a = esc_cp(e);
            have_a = true;
        } else {
            a = peek(x);
            x->pos++;
            have_a = true;
        }

        if (!have_a) break;
        b = a;
        if (peek(x) == '-' && x->pos + 1 < x->pn && x->pcp[x->pos + 1] != ']') {
            x->pos++; /* '-' */
            if (peek(x) == '\\') {
                uint32_t e;
                x->pos++;
                e = peek(x);
                if (e == 0) { rerr(x, x->pos, "Character class ends with a backslash"); return -1; }
                x->pos++;
                b = esc_cp(e);
            } else {
                b = peek(x);
                x->pos++;
            }
            if (b < a) {
                rerr(x, x->pos, "Character class range start is greater than end");
                return -1;
            }
        }
        cls_add(c, a, b);
    }

    if (x->bad) return -1;
    if (!closed) {
        rerr(x, x->pos, "Character class missing closing bracket ]");
        return -1;
    }
    return idx;
}

static Node *p_atom(Ctx *x, int depth) {
    uint32_t cp;
    Node *n;

    if (depth > RE_MAX_NEST) {
        rerr(x, x->pos, "Regex nesting exceeds 64 levels");
        return NULL;
    }
    if (x->pos >= x->pn) return new_node(x, N_EMPTY);

    cp = peek(x);

    if (cp == '(') {
        int gid;
        Node *child;
        x->pos++;
        if (peek(x) == '?') {
            rerr(x, x->pos, "Unsupported (?...) construct (lookaround / named groups / inline flags); "
                           "supported: literals . * + ? {m,n} [] [^] ^ $ | () \\d \\w \\s \\D \\W \\S \\1..\\9");
            return NULL;
        }
        x->ngroups++;
        if (x->ngroups > RE_MAX_GROUPS) {
            rerr(x, x->pos, "Too many capture groups (at most 9)");
            return NULL;
        }
        gid = x->ngroups;
        child = p_alt(x, depth + 1);
        if (x->bad || child == NULL) return NULL;
        if (peek(x) != ')') {
            rerr(x, x->pos, "Group missing closing parenthesis )");
            return NULL;
        }
        x->pos++;
        n = new_node(x, N_GROUP);
        if (!n) return NULL;
        n->gid = gid;
        n->x = child;
        return n;
    }
    if (cp == '[') {
        int ci = parse_class(x, depth + 1);
        if (ci < 0) return NULL;
        n = new_node(x, N_CLASS);
        if (!n) return NULL;
        n->cls = ci;
        return n;
    }
    if (cp == '.') { x->pos++; return new_node(x, N_ANY); }
    if (cp == '^') { x->pos++; return new_node(x, N_BOL); }
    if (cp == '$') { x->pos++; return new_node(x, N_EOL); }
    if (cp == '*') { rerr(x, x->pos, "Quantifier * has nothing to repeat"); return NULL; }
    if (cp == '+') { rerr(x, x->pos, "Quantifier + has nothing to repeat"); return NULL; }
    if (cp == '?') { rerr(x, x->pos, "Quantifier ? has nothing to repeat"); return NULL; }
    if (cp == '{') { rerr(x, x->pos, "Quantifier {m,n} has nothing to repeat"); return NULL; }

    if (cp == '\\') {
        uint32_t e;
        x->pos++;
        if (x->pos >= x->pn) {
            rerr(x, x->pos, "Regex cannot end with a backslash");
            return NULL;
        }
        e = peek(x);
        x->pos++;
        if (e >= '1' && e <= '9') {
            int g = (int)(e - '0');
            if (g > x->ngroups) {
                rerr(x, x->pos, "Backreference refers to a nonexistent group");
                return NULL;
            }
            n = new_node(x, N_BACKREF);
            if (!n) return NULL;
            n->gid = g;
            return n;
        }
        if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
            Class *c;
            if (x->ncl >= RE_MAX_CLASSES) {
                rerr(x, x->pos, "Regex too complex: too many character classes");
                return NULL;
            }
            c = &x->classes[x->ncl++];
            memset(c, 0, sizeof *c);
            if (e == 'd') cls_add_digit(c);
            else if (e == 'w') cls_add_word(c);
            else if (e == 's') cls_add_space(c);
            else if (e == 'D') { cls_add_digit(c); c->neg = true; }
            else if (e == 'W') { cls_add_word(c); c->neg = true; }
            else { cls_add_space(c); c->neg = true; }
            n = new_node(x, N_CLASS);
            if (!n) return NULL;
            n->cls = x->ncl - 1;
            return n;
        }
        if (e == 'p' || e == 'P') {
            rerr(x, x->pos, "Unicode property class \\p is not supported; supported: \\d \\w \\s \\D \\W \\S \\1..\\9");
            return NULL;
        }
        if (e == 'b' || e == 'B') {
            rerr(x, x->pos, "Word boundary \\b is not supported; supported: \\d \\w \\s \\D \\W \\S \\1..\\9");
            return NULL;
        }
        n = new_node(x, N_CHAR);
        if (!n) return NULL;
        n->ch = esc_cp(e);
        return n;
    }

    x->pos++;
    n = new_node(x, N_CHAR);
    if (!n) return NULL;
    n->ch = cp;
    return n;
}

/* Parse {m} / {m,n} / {m,}; on entry pos points to '{' */
static bool parse_brace(Ctx *x, int *pmin, int *pmax) {
    int lo = 0, hi = -1, digits = 0;
    x->pos++; /* '{' */
    while (peek(x) >= '0' && peek(x) <= '9') {
        lo = lo * 10 + (int)(peek(x) - '0');
        if (lo > 1000) { rerr(x, x->pos, "The lower bound of {m,n} cannot exceed 1000"); return false; }
        x->pos++;
        digits++;
    }
    if (digits == 0) { rerr(x, x->pos, "{m,n} missing lower bound digit"); return false; }

    if (peek(x) == '}') {
        hi = lo;
        x->pos++;
    } else if (peek(x) == ',') {
        int hd = 0;
        x->pos++;
        hi = 0;
        while (peek(x) >= '0' && peek(x) <= '9') {
            hi = hi * 10 + (int)(peek(x) - '0');
            if (hi > 1000) { rerr(x, x->pos, "The upper bound of {m,n} cannot exceed 1000"); return false; }
            x->pos++;
            hd++;
        }
        if (hd == 0) hi = -1;
        if (hi >= 0 && hi < lo) { rerr(x, x->pos, "{m,n} requires m <= n"); return false; }
        if (peek(x) != '}') { rerr(x, x->pos, "{m,n} missing closing brace }"); return false; }
        x->pos++;
    } else {
        rerr(x, x->pos, "Invalid {m,n} form");
        return false;
    }
    *pmin = lo;
    *pmax = hi;
    return true;
}

static Node *p_rep(Ctx *x, int depth) {
    Node *atom = p_atom(x, depth);
    if (!atom || x->bad) return NULL;

    for (;;) {
        uint32_t cp = peek(x);
        int mn = 1, mx = 1;
        Node *rep;

        if (cp == '*') { mn = 0; mx = -1; x->pos++; }
        else if (cp == '+') { mn = 1; mx = -1; x->pos++; }
        else if (cp == '?') { mn = 0; mx = 1; x->pos++; }
        else if (cp == '{') {
            if (!parse_brace(x, &mn, &mx)) return NULL;
        } else {
            break;
        }

        if (atom->op == N_REP) {
            rerr(x, x->pos, "Cannot quantify an already quantified expression");
            return NULL;
        }
        if (peek(x) == '?') {
            rerr(x, x->pos, "Lazy quantifiers (*? +? ?? {m,n}?) are not supported");
            return NULL;
        }
        rep = new_node(x, N_REP);
        if (!rep) return NULL;
        rep->min = mn;
        rep->max = mx;
        rep->x = atom;
        atom = rep;
    }
    return atom;
}

static Node *p_cat(Ctx *x, int depth) {
    Node *first = NULL;
    Node *last = NULL;

    while (!x->bad && x->pos < x->pn) {
        uint32_t cp = peek(x);
        Node *item;
        Node *cat;
        if (cp == '|' || cp == ')') break;
        item = p_rep(x, depth);
        if (x->bad || !item) return NULL;
        if (!first) {
            first = item;
            last = item;
        } else {
            cat = new_node(x, N_CAT);
            if (!cat) return NULL;
            cat->x = last;
            cat->y = item;
            last = cat;
        }
    }
    /* The concatenation tree accumulates in last; must return last, not first (first is only the first atom,
     * returning it drops the second and later atoms, so a multi-token regex matches only the first token). */
    if (!last) last = new_node(x, N_EMPTY);
    return last;
}

static Node *p_alt(Ctx *x, int depth) {
    Node *left = p_cat(x, depth);
    if (!left || x->bad) return NULL;
    while (peek(x) == '|') {
        Node *right;
        Node *alt;
        x->pos++;
        right = p_cat(x, depth);
        if (!right || x->bad) return NULL;
        alt = new_node(x, N_ALT);
        if (!alt) return NULL;
        alt->x = left;
        alt->y = right;
        left = alt;
    }
    return left;
}

/* ---------------- AST -> instructions ---------------- */

static int comp(Ctx *x, Node *n) {
    int i;
    if (!n || x->bad) return -1;
    switch (n->op) {
    case N_EMPTY:
        return 0;
    case N_CHAR: {
        int idx = emit(x, I_CHAR);
        if (idx < 0) return -1;
        x->prog[idx].ch = n->ch;
        return 0;
    }
    case N_ANY: return emit(x, I_ANY) < 0 ? -1 : 0;
    case N_CLASS: {
        int idx = emit(x, I_CLASS);
        if (idx < 0) return -1;
        x->prog[idx].cls = n->cls;
        return 0;
    }
    case N_BOL: return emit(x, I_BOL) < 0 ? -1 : 0;
    case N_EOL: return emit(x, I_EOL) < 0 ? -1 : 0;
    case N_BACKREF: {
        int idx = emit(x, I_BACKREF);
        if (idx < 0) return -1;
        x->prog[idx].gid = n->gid;
        return 0;
    }
    case N_GROUP: {
        int s = emit(x, I_SAVE);
        if (s < 0) return -1;
        x->prog[s].gid = n->gid * 2;
        if (comp(x, n->x) < 0) return -1;
        s = emit(x, I_SAVE);
        if (s < 0) return -1;
        x->prog[s].gid = n->gid * 2 + 1;
        return 0;
    }
    case N_CAT:
        if (comp(x, n->x) < 0) return -1;
        return comp(x, n->y);
    case N_ALT: {
        int sp = emit(x, I_SPLIT);
        int jmp;
        if (sp < 0) return -1;
        x->prog[sp].a = x->plen;
        if (comp(x, n->x) < 0) return -1;
        jmp = emit(x, I_JMP);
        if (jmp < 0) return -1;
        x->prog[sp].b = x->plen;
        if (comp(x, n->y) < 0) return -1;
        x->prog[jmp].a = x->plen;
        return 0;
    }
    case N_REP: {
        for (i = 0; i < n->min; i++) {
            if (comp(x, n->x) < 0) return -1;
        }
        if (n->max < 0) {
            int l1 = x->plen;
            int sp = emit(x, I_SPLIT);
            int jmp;
            if (sp < 0) return -1;
            x->prog[sp].a = x->plen;
            if (comp(x, n->x) < 0) return -1;
            jmp = emit(x, I_JMP);
            if (jmp < 0) return -1;
            x->prog[jmp].a = l1;
            x->prog[sp].b = x->plen;
        } else {
            for (i = n->min; i < n->max; i++) {
                int sp = emit(x, I_SPLIT);
                if (sp < 0) return -1;
                x->prog[sp].a = x->plen;
                if (comp(x, n->x) < 0) return -1;
                x->prog[sp].b = x->plen;
            }
        }
        return 0;
    }
    default:
        rerr(x, x->pos, "Internal error: unknown AST node");
        return -1;
    }
}

static bool re_compile(Str *pat, Ctx *x) {
    Node *root;
    size_t pos = 0;

    memset(x, 0, sizeof *x);
    while (pos < pat->len_bytes) {
        uint32_t cp;
        size_t next;
        if (x->pn >= RE_MAX_PATTERN_CP) {
            snprintf(x->err, sizeof x->err, "Pattern too long (at most %d code points)", RE_MAX_PATTERN_CP);
            x->bad = true;
            return false;
        }
        if (!utf8_decode_at(pat->data, pat->len_bytes, pos, &cp, &next)) {
            snprintf(x->err, sizeof x->err, "Pattern contains invalid UTF-8 bytes (byte offset %zu)", pos);
            x->bad = true;
            x->errpos = (int)pos;
            return false;
        }
        x->pcp[x->pn++] = cp;
        pos = next;
    }

    root = p_alt(x, 0);
    if (!root || x->bad) return false;
    if (x->pos < x->pn) {
        rerr(x, x->pos, "Extra closing parenthesis )");
        return false;
    }
    if (comp(x, root) < 0) return false;
    if (emit(x, I_MATCH) < 0) return false;
    return true;
}

/* ---------------- Execution ---------------- */

/* 1 match / 0 no match / -1 step limit exceeded or out of memory */
static int re_exec(const Ctx *x, const uint32_t *t, int n, int start,
                   int *caps, char *err, size_t errcap) {
    int pc = 0, sp = start;
    long steps = 0;
    BT *stack;
    size_t sp_n = 0, cap_n = 1 << 14;

    stack = (BT *)siu_malloc(cap_n * sizeof(BT));
    if (!stack) {
        snprintf(err, errcap, "Out of memory");
        return -1;
    }
    for (int i = 0; i < 2 * (RE_MAX_GROUPS + 1); i++) caps[i] = -1;

    for (;;) {
        const Inst *in;
        steps++;
        if (steps > RE_MAX_STEPS) {
            snprintf(err, errcap, "Regex execution step limit exceeded (possible catastrophic backtracking)");
            siu_free(stack);
            return -1;
        }
        if (pc < 0 || pc >= x->plen) goto backtrack;
        in = &x->prog[pc];
        switch (in->op) {
        case I_CHAR:
            if (sp < n && t[sp] == in->ch) { pc++; sp++; break; }
            goto backtrack;
        case I_ANY:
            if (sp < n && t[sp] != '\n') { pc++; sp++; break; }
            goto backtrack;
        case I_CLASS:
            if (sp < n && cls_match(&x->classes[in->cls], t[sp])) { pc++; sp++; break; }
            goto backtrack;
        case I_BOL:
            if (sp == 0) { pc++; break; }
            goto backtrack;
        case I_EOL:
            if (sp == n) { pc++; break; }
            goto backtrack;
        case I_SAVE:
            if (in->gid >= 0 && in->gid < 2 * (RE_MAX_GROUPS + 1)) caps[in->gid] = sp;
            pc++;
            break;
        case I_BACKREF: {
            int a = caps[in->gid * 2];
            int b = caps[in->gid * 2 + 1];
            int len, k;
            if (a < 0 || b < 0 || b < a) goto backtrack;
            len = b - a;
            if (sp + len > n) goto backtrack;
            for (k = 0; k < len; k++) {
                if (t[sp + k] != t[a + k]) goto backtrack;
            }
            sp += len;
            pc++;
            break;
        }
        case I_SPLIT: {
            BT st;
            if (sp_n >= cap_n) {
                size_t ncap = cap_n * 2;
                BT *ns;
                if (ncap > RE_MAX_STATES) ncap = RE_MAX_STATES;
                if (cap_n >= RE_MAX_STATES) {
                    snprintf(err, errcap, "Regex execution step limit exceeded (too many backtracking states)");
                    siu_free(stack);
                    return -1;
                }
                ns = (BT *)siu_realloc(stack, ncap * sizeof(BT));
                if (!ns) {
                    snprintf(err, errcap, "Out of memory");
                    siu_free(stack);
                    return -1;
                }
                stack = ns;
                cap_n = ncap;
            }
            st.pc = in->b;
            st.sp = sp;
            memcpy(st.cap, caps, sizeof st.cap);
            stack[sp_n++] = st;
            pc = in->a;
            break;
        }
        case I_JMP:
            pc = in->a;
            break;
        case I_MATCH:
            /* The outer match has no N_GROUP, so the whole match range [start, sp) is recorded here;
             * caps[0]/caps[1] are the start/end required by docs (code-point indexes, end exclusive). */
            caps[0] = start;
            caps[1] = sp;
            siu_free(stack);
            return 1;
        default:
            snprintf(err, errcap, "Internal error: invalid regex instruction %d", in->op);
            siu_free(stack);
            return -1;
        }
        continue;

    backtrack:
        if (sp_n == 0) {
            siu_free(stack);
            return 0;
        }
        sp_n--;
        pc = stack[sp_n].pc;
        sp = stack[sp_n].sp;
        memcpy(caps, stack[sp_n].cap, sizeof stack[sp_n].cap);
    }
}

/* ---------------- Interop with Siu values ---------------- */

static uint32_t *decode_text(Str *s, int *out_n) {
    uint32_t *t;
    size_t pos = 0;
    int n = 0;
    if (s->len_bytes == 0) {
        t = (uint32_t *)siu_malloc(sizeof(uint32_t));
        if (!t) return NULL;
        *out_n = 0;
        return t;
    }
    t = (uint32_t *)siu_malloc(s->len_cp * sizeof(uint32_t));
    if (!t) return NULL;
    while (pos < s->len_bytes) {
        uint32_t cp;
        size_t next;
        if (!utf8_decode_at(s->data, s->len_bytes, pos, &cp, &next)) break;
        t[n++] = cp;
        pos = next;
    }
    *out_n = n;
    return t;
}

static Value slice_str(Str *s, int a, int b) {
    size_t ba, bb;
    Str *r;
    if (a < 0) a = 0;
    if (b < a) b = a;
    ba = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)a);
    bb = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)b);
    if (ba == (size_t)-1 || bb == (size_t)-1) return v_str("");
    r = str_new(s->data + ba, bb - ba);
    if (!r) return v_str("");
    return v_str_owned(r);
}

/* Build {text, start, end, groups}; return v_nil on failure and let the caller detect OOM */
static Value build_match(Str *s, const int *caps, int ngroups, bool *oom) {
    Map *m = map_new();
    List *groups;
    Value textv;
    int i;

    *oom = false;
    if (!m) { *oom = true; return v_nil(); }

    textv = slice_str(s, caps[0], caps[1]);
    if (!map_set(m, "text", textv)) { map_release(m); *oom = true; return v_nil(); }
    if (!map_set(m, "start", v_int((int64_t)caps[0]))) { map_release(m); *oom = true; return v_nil(); }
    if (!map_set(m, "end", v_int((int64_t)caps[1]))) { map_release(m); *oom = true; return v_nil(); }

    groups = list_new();
    if (!groups) { map_release(m); *oom = true; return v_nil(); }
    for (i = 1; i <= ngroups; i++) {
        Value g = (caps[i * 2] >= 0 && caps[i * 2 + 1] >= 0)
                      ? slice_str(s, caps[i * 2], caps[i * 2 + 1])
                      : v_nil();
        if (!list_push(groups, g)) {
            value_release(g);
            list_release(groups);
            map_release(m);
            *oom = true;
            return v_nil();
        }
    }
    if (!map_set(m, "groups", v_list(groups))) { map_release(m); *oom = true; return v_nil(); }
    return v_map(m);
}

static Status prepare(NativeCall *c, Str *pat, Ctx *x, Str **text, uint32_t **tcps, int *tn) {
    if (!re_compile(pat, x)) {
        return nat_raise(c, SIU_E0515, "Invalid pattern: %s (pattern index %d)", x->err, x->errpos);
    }
    *tcps = decode_text(*text, tn);
    if (!*tcps) return nat_raise(c, SIU_E9000, "Out of memory");
    return SIU_OK;
}

static Status exec_or_raise(NativeCall *c, const Ctx *x, int rc, const char *err) {
    (void)x;
    if (rc < 0) return nat_raise(c, SIU_E0515, "%s", err);
    return SIU_OK;
}

static Status fn_match(NativeCall *c) {
    Str *pat, *s;
    Ctx x;
    uint32_t *t = NULL;
    int n = 0, i, rc = 0;
    char err[128] = {0};
    int caps[2 * (RE_MAX_GROUPS + 1)];
    bool oom = false;

    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 0, &pat) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &s) != SIU_OK) return SIU_ERR;
    if (prepare(c, pat, &x, &s, &t, &n) != SIU_OK) return SIU_ERR;

    for (i = 0; i <= n; i++) {
        rc = re_exec(&x, t, n, i, caps, err, sizeof err);
        if (rc < 0) { siu_free(t); return exec_or_raise(c, &x, rc, err); }
        if (rc == 1) break;
    }
    siu_free(t);
    if (rc != 1) { nat_return_nil(c); return SIU_OK; }

    {
        Value r = build_match(s, caps, x.ngroups, &oom);
        if (oom) return nat_raise(c, SIU_E9000, "Out of memory");
        nat_return(c, r);
    }
    return SIU_OK;
}

static Status fn_find_all(NativeCall *c) {
    Str *pat, *s;
    Ctx x;
    uint32_t *t = NULL;
    int n = 0, start = 0;
    char err[128] = {0};
    int caps[2 * (RE_MAX_GROUPS + 1)];
    List *out;

    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 0, &pat) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &s) != SIU_OK) return SIU_ERR;
    if (prepare(c, pat, &x, &s, &t, &n) != SIU_OK) return SIU_ERR;

    out = list_new();
    if (!out) { siu_free(t); return nat_raise(c, SIU_E9000, "Out of memory"); }

    while (start <= n) {
        int rc = re_exec(&x, t, n, start, caps, err, sizeof err);
        if (rc < 0) {
            list_release(out);
            siu_free(t);
            return exec_or_raise(c, &x, rc, err);
        }
        if (rc == 0) {
            /* No match at the current position: advance one code point and keep scanning (find all matches left to right) */
            start++;
            continue;
        }

        {
            bool oom = false;
            Value m = build_match(s, caps, x.ngroups, &oom);
            if (oom) {
                list_release(out);
                siu_free(t);
                return nat_raise(c, SIU_E9000, "Out of memory");
            }
            if (!list_push(out, m)) {
                value_release(m);
                list_release(out);
                siu_free(t);
                return nat_raise(c, SIU_E9000, "Out of memory");
            }
        }

        if (caps[1] == caps[0]) {
            start = caps[1] + 1;
        } else {
            start = caps[1];
        }
    }
    siu_free(t);
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* Expand the replacement string: \1..\9 -> the corresponding group (empty if it did not participate in the match); everything else is copied as-is */
static bool append_repl(StrBuf *sb, Str *repl, Str *src, const int *caps) {
    size_t i = 0;
    while (i < repl->len_bytes) {
        unsigned char ch = (unsigned char)repl->data[i];
        if (ch == '\\' && i + 1 < repl->len_bytes) {
            char d = repl->data[i + 1];
            if (d >= '1' && d <= '9') {
                int g = d - '0';
                if (caps[g * 2] >= 0 && caps[g * 2 + 1] >= 0) {
                    size_t ba = utf8_byte_of_cp(src->data, src->len_bytes, (size_t)caps[g * 2]);
                    size_t bb = utf8_byte_of_cp(src->data, src->len_bytes, (size_t)caps[g * 2 + 1]);
                    if (ba != (size_t)-1 && bb != (size_t)-1 && bb >= ba) {
                        if (!sb_append_len(sb, src->data + ba, bb - ba)) return false;
                    }
                }
                i += 2;
                continue;
            }
        }
        if (!sb_appendc(sb, (char)ch)) return false;
        i++;
    }
    return true;
}

static Status fn_replace(NativeCall *c) {
    Str *pat, *s, *repl;
    Ctx x;
    uint32_t *t = NULL;
    int n = 0, start = 0, last_byte = 0;
    char err[128] = {0};
    int caps[2 * (RE_MAX_GROUPS + 1)];
    StrBuf sb;
    char *out;
    Str *r;

    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 0, &pat) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &s) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 2, &repl) != SIU_OK) return SIU_ERR;
    if (prepare(c, pat, &x, &s, &t, &n) != SIU_OK) return SIU_ERR;

    sb_init(&sb);
    while (start <= n) {
        int rc = re_exec(&x, t, n, start, caps, err, sizeof err);
        if (rc < 0) {
            sb_free(&sb);
            siu_free(t);
            return exec_or_raise(c, &x, rc, err);
        }
        if (rc == 0) {
            /* No match at the current position: copy one code point as-is and advance, to avoid an early stop that yields a no-op */
            if (start < n) {
                size_t ba = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)start);
                size_t bb = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)start + 1);
                if (ba == (size_t)-1 || bb == (size_t)-1 || bb > s->len_bytes) break;
                if (!sb_append_len(&sb, s->data + ba, bb - ba)) {
                    sb_free(&sb); siu_free(t);
                    return nat_raise(c, SIU_E9000, "Out of memory");
                }
                last_byte = (int)bb;
            }
            start++;
            continue;
        }

        {
            size_t b0 = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)caps[0]);
            size_t b1;
            if (b0 == (size_t)-1) { start++; continue; }
            if (b0 > (size_t)last_byte) {
                if (!sb_append_len(&sb, s->data + last_byte, b0 - (size_t)last_byte)) {
                    sb_free(&sb); siu_free(t);
                    return nat_raise(c, SIU_E9000, "Out of memory");
                }
            }
            if (!append_repl(&sb, repl, s, caps)) {
                sb_free(&sb); siu_free(t);
                return nat_raise(c, SIU_E9000, "Out of memory");
            }
            b1 = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)caps[1]);
            if (b1 == (size_t)-1) b1 = s->len_bytes;
            last_byte = (int)b1;
        }

        if (caps[1] == caps[0]) {
            /* Zero-width match: copy the current code point as-is and advance, to avoid an infinite loop */
            if (caps[1] < n) {
                size_t ba = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)caps[1]);
                size_t bb = utf8_byte_of_cp(s->data, s->len_bytes, (size_t)caps[1] + 1);
                if (ba == (size_t)-1 || bb == (size_t)-1 || bb > s->len_bytes) break;
                if (!sb_append_len(&sb, s->data + ba, bb - ba)) {
                    sb_free(&sb); siu_free(t);
                    return nat_raise(c, SIU_E9000, "Out of memory");
                }
                last_byte = (int)bb;
                start = caps[1] + 1;
            } else {
                start = n + 1;
            }
        } else {
            start = caps[1];
        }
    }
    if (last_byte < (int)s->len_bytes) {
        if (!sb_append_len(&sb, s->data + last_byte, s->len_bytes - (size_t)last_byte)) {
            sb_free(&sb); siu_free(t);
            return nat_raise(c, SIU_E9000, "Out of memory");
        }
    }
    siu_free(t);

    out = sb_take(&sb);
    if (!out) return nat_raise(c, SIU_E9000, "Out of memory");
    r = str_from_cstr(out);
    siu_free(out);
    if (!r) return nat_raise(c, SIU_E9000, "Out of memory");
    nat_return(c, v_str_owned(r));
    return SIU_OK;
}

static Status fn_test(NativeCall *c) {
    Str *pat, *s;
    Ctx x;
    uint32_t *t = NULL;
    int n = 0, i;
    char err[128] = {0};
    int caps[2 * (RE_MAX_GROUPS + 1)];

    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 0, &pat) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &s) != SIU_OK) return SIU_ERR;
    if (prepare(c, pat, &x, &s, &t, &n) != SIU_OK) return SIU_ERR;

    for (i = 0; i <= n; i++) {
        int rc = re_exec(&x, t, n, i, caps, err, sizeof err);
        if (rc < 0) { siu_free(t); return exec_or_raise(c, &x, rc, err); }
        if (rc == 1) { siu_free(t); nat_return(c, v_bool(true)); return SIU_OK; }
    }
    siu_free(t);
    nat_return(c, v_bool(false));
    return SIU_OK;
}

/* ---------------- Registry ---------------- */

static const NativeEntry entries[] = {
    { "re", "match",    fn_match,    2, 2, false,
      "match(pattern, s) -> map|nil", "map|nil", "raise:SIU-E0515", false, 125 },
    { "re", "find_all", fn_find_all, 2, 2, false,
      "find_all(pattern, s) -> list<map>", "list<map>", "raise:SIU-E0515", false, 126 },
    { "re", "replace",  fn_replace,  3, 3, false,
      "replace(pattern, s, repl) -> str", "str", "raise:SIU-E0515", false, 127 },
    { "re", "test",     fn_test,     2, 2, false,
      "test(pattern, s) -> bool", "bool", "raise:SIU-E0515", false, 128 },
};

size_t mod_re_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof(entries) / sizeof(entries[0]);
}
