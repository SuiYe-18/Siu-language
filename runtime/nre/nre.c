/* nre.c - Regex engine for the Siu native PE backend (freestanding, no libc)
 *
 * Semantics are aligned line by line with src/mod_re.c: pattern -> instruction sequence -> explicit stack backtracking,
 * all lengths/indexes are Unicode code points. This file uses no libc symbols:
 * memory, value construction, and errors all call back into the native runtime through the NreApi function pointer table.
 *
 * The compiled artifact is packed by tools/build_nre_blob.ps1 into one relocatable code block,
 * generating src/nre_blob.h embedded into siu.exe; only when a program references re.*
 * does nativegen append this code to the target EXE's .text.
 */
typedef unsigned long long u64;
typedef long long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned char u8;

typedef struct NreApi NreApi;
struct NreApi {
    void *(*alloc)(u64);
    void *(*realloc)(void *, u64);
    void  (*dealloc)(void *);
    void *(*str_new)(const char *, u64);  /* -> V* (tag=3) */
    void *(*list_new)(void);
    void  (*list_push)(void *, void *);
    void *(*int_new)(i64);
    void *(*bool_new)(i64);
    void *(*map_new)(void);
    void  (*map_set)(void *, void *, void *);
    void  (*fail)(const char *, u64);     /* Write to stderr and exit, does not return */
    void *nil;                            /* Points to the nil value with tag=7 */
};

/* Native value record layout (nativegen's V): [0]=tag [8]=payload [16]=len/count [24]=cap */
typedef struct { i64 tag; i64 a; i64 b; i64 c; } V;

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
    i32 nr;
    u32 lo[RE_MAX_RANGES];
    u32 hi[RE_MAX_RANGES];
    i32 neg;
} RClass;

typedef struct {
    i32 op;
    i32 a;
    i32 b;
    u32 ch;
    i32 cls;
    i32 gid;
} Inst;

enum { I_CHAR = 0, I_ANY, I_CLASS, I_BOL, I_EOL, I_SAVE, I_BACKREF, I_SPLIT, I_JMP, I_MATCH };

typedef struct RNode RNode;
struct RNode {
    i32 op;
    u32 ch;
    i32 cls;
    i32 gid;
    i32 mn;
    i32 mx;   /* -1 = no limit */
    RNode *x;
    RNode *y;
};

enum { N_EMPTY = 0, N_CHAR, N_ANY, N_CLASS, N_BOL, N_EOL, N_GROUP, N_CAT, N_ALT, N_REP, N_BACKREF };

/* Compile-time/run-time error messages (identical to src/mod_re.c) */
enum {
    M_NODES = 0, M_PROG, M_CLASSES, M_CLS_BSLASH, M_CLS_RANGE, M_CLS_RBRACKET,
    M_PROPS, M_NEST, M_QLOOK, M_GROUPS, M_GROUP_CLOSE,
    M_QSTAR, M_QPLUS, M_QQUEST, M_QBRACE, M_TRAIL_BSLASH, M_BACKREF,
    M_WORDB, M_PAT_LONG, M_PAT_UTF8, M_EXTRA_RPAREN,
    M_BRACE_LO, M_BRACE_HI, M_BRACE_NOLO, M_BRACE_ORDER, M_BRACE_RBRACE, M_BRACE_FORM,
    M_STEPS, M_STATES, M_OOM, M_AST, M_INST, M_REP_AGAIN, M_LAZY,
    M_COUNT
};

/* Return message literals directly by id: no pointer array, to avoid absolute addresses in the block. */
static const char *msg_of(i32 id) {
    switch (id) {
    case M_NODES:       return "Regex too complex: too many nodes";
    case M_PROG:        return "Regex too complex: too many instructions";
    case M_CLASSES:     return "Regex too complex: too many character classes";
    case M_CLS_BSLASH:  return "Character class ends with a backslash";
    case M_CLS_RANGE:   return "Character class range start is greater than end";
    case M_CLS_RBRACKET:return "Character class missing closing bracket ]";
    case M_PROPS:       return "Unicode property class \\p is not supported";
    case M_NEST:        return "Regex nesting exceeds 64 levels";
    case M_QLOOK:       return "Unsupported (?...) construct (lookaround / named groups / inline flags); supported: literals . * + ? {m,n} [] [^] ^ $ | () \\d \\w \\s \\D \\W \\S \\1..\\9";
    case M_GROUPS:      return "Too many capture groups (at most 9)";
    case M_GROUP_CLOSE: return "Group missing closing parenthesis )";
    case M_QSTAR:       return "Quantifier * has nothing to repeat";
    case M_QPLUS:       return "Quantifier + has nothing to repeat";
    case M_QQUEST:      return "Quantifier ? has nothing to repeat";
    case M_QBRACE:      return "Quantifier {m,n} has nothing to repeat";
    case M_TRAIL_BSLASH:return "Regex cannot end with a backslash";
    case M_BACKREF:     return "Backreference refers to a nonexistent group";
    case M_WORDB:       return "Word boundary \\b is not supported; supported: \\d \\w \\s \\D \\W \\S \\1..\\9";
    case M_PAT_LONG:    return "Pattern too long (at most 1024 code points)";
    case M_PAT_UTF8:    return "Pattern contains invalid UTF-8 bytes";
    case M_EXTRA_RPAREN:return "Extra closing parenthesis )";
    case M_BRACE_LO:    return "The lower bound of {m,n} cannot exceed 1000";
    case M_BRACE_HI:    return "The upper bound of {m,n} cannot exceed 1000";
    case M_BRACE_NOLO:  return "{m,n} missing lower bound digit";
    case M_BRACE_ORDER: return "{m,n} requires m <= n";
    case M_BRACE_RBRACE:return "{m,n} missing closing brace }";
    case M_BRACE_FORM:  return "Invalid {m,n} form";
    case M_STEPS:       return "Regex execution step limit exceeded (possible catastrophic backtracking)";
    case M_STATES:      return "Regex execution step limit exceeded (too many backtracking states)";
    case M_OOM:         return "Out of memory";
    case M_AST:         return "Internal error: unknown AST node";
    case M_INST:        return "Internal error: invalid regex instruction";
    case M_REP_AGAIN:   return "Cannot quantify an already quantified expression";
    case M_LAZY:        return "Lazy quantifiers (*? +? ?? {m,n}?) are not supported";
    default:            return "Internal error";
    }
}

typedef struct {
    Inst     prog[RE_MAX_PROG];
    i32      plen;
    RNode    nodes[RE_MAX_NODES];
    i32      nn;
    RClass   classes[RE_MAX_CLASSES];
    i32      ncl;
    i32      ngroups;
    u32      pcp[RE_MAX_PATTERN_CP];
    i32      pn;
    i32      pos;
    i32      errcode;
    i32      errpos;
    i32      bad;
} Ctx;

typedef struct {
    i32 pc;
    i32 sp;
    i32 cap[2 * (RE_MAX_GROUPS + 1)];
} BT;

/* ---------------- libc-free helpers ---------------- */

static u64 n_strlen(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static void n_copy(void *dst, const void *src, u64 n) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    u64 i;
    for (i = 0; i < n; i++) d[i] = s[i];
}

static void n_zero(void *dst, u64 n) {
    u8 *d = (u8 *)dst;
    u64 i;
    for (i = 0; i < n; i++) d[i] = 0;
}

typedef struct {
    char *p;
    u64 len;
    u64 cap;
    i32 bad;
} Buf;

static void buf_init(Buf *b) { b->p = (char *)0; b->len = 0; b->cap = 0; b->bad = 0; }

static void buf_push(NreApi *api, Buf *b, const char *s, u64 n) {
    u64 need;
    if (b->bad) return;
    need = b->len + n;
    if (need > b->cap) {
        u64 ncap = b->cap ? b->cap : 128;
        char *np;
        while (ncap < need) ncap *= 2;
        np = (char *)(b->p ? api->realloc(b->p, ncap) : api->alloc(ncap));
        if (!np) { b->bad = 1; return; }
        b->p = np;
        b->cap = ncap;
    }
    n_copy(b->p + b->len, s, n);
    b->len += n;
}

/* Error reporting: assemble one whole line then make a single callback (api->fail writes stderr and exits 70 internally, does not return) */
static void die(NreApi *api, i32 msgid) {
    Buf b;
    buf_init(&b);
    buf_push(api, &b, "error[SIU-E0515]: ", n_strlen("error[SIU-E0515]: "));
    buf_push(api, &b, msg_of(msgid), n_strlen(msg_of(msgid)));
    buf_push(api, &b, "\n", 1);
    api->fail(b.p, b.len);
}

/* Error report with a pattern index: "error[SIU-E0515]: Invalid pattern: " + msg + " (pattern index N)" */
static void die_pat(NreApi *api, i32 msgid, i32 pos) {
    const char *suf = " (pattern index ";
    const char *end = ")\n";
    char num[16];
    i32 k = 0, i;
    u32 v;
    Buf b;

    if (pos < 0) pos = 0;
    v = (u32)pos;
    if (v == 0) {
        num[k++] = '0';
    } else {
        char tmp[16];
        i32 t = 0;
        while (v > 0) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }
        for (i = t - 1; i >= 0; i--) num[k++] = tmp[i];
    }
    buf_init(&b);
    buf_push(api, &b, "error[SIU-E0515]: Invalid pattern: ", n_strlen("error[SIU-E0515]: Invalid pattern: "));
    buf_push(api, &b, msg_of(msgid), n_strlen(msg_of(msgid)));
    buf_push(api, &b, suf, n_strlen(suf));
    buf_push(api, &b, num, (u64)k);
    buf_push(api, &b, end, n_strlen(end));
    api->fail(b.p, b.len);
}

static void die_oom(NreApi *api) {
    Buf b;
    buf_init(&b);
    buf_push(api, &b, "error[SIU-E9000]: Out of memory\n", n_strlen("error[SIU-E9000]: Out of memory\n"));
    api->fail(b.p, b.len);
}

/* ---------------- UTF-8 ---------------- */

static i32 cp_valid(u32 cp) {
    if (cp > 0x10FFFFu) return 0;
    if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
    return 1;
}

/* Decode the code point at position at; return 0 on out-of-range/invalid */
static i32 utf8_decode_at(const char *s, u64 len, u64 at, u32 *cp, u64 *next) {
    const u8 *p = (const u8 *)s;
    u8 c;
    u64 need, k;
    u32 v;

    if (at >= len) return 0;
    c = p[at];
    if (c <= 0x7Fu) { if (cp) *cp = c; if (next) *next = at + 1; return 1; }
    if (c >= 0xC2u && c <= 0xDFu) need = 2;
    else if (c >= 0xE0u && c <= 0xEFu) need = 3;
    else if (c >= 0xF0u && c <= 0xF4u) need = 4;
    else return 0;
    if (at + need > len) return 0;
    if (need == 2) v = (u32)(c & 0x1Fu);
    else if (need == 3) v = (u32)(c & 0x0Fu);
    else v = (u32)(c & 0x07u);
    for (k = 1; k < need; k++) {
        u8 cc = p[at + k];
        if (cc < 0x80u || cc > 0xBFu) return 0;
        v = (v << 6) | (u32)(cc & 0x3Fu);
    }
    if (!cp_valid(v)) return 0;
    if (cp) *cp = v;
    if (next) *next = at + need;
    return 1;
}

/* Byte offset of the cp_index-th code point; return (u64)-1 on out-of-range/invalid */
static u64 utf8_byte_of_cp(const char *s, u64 len_bytes, u64 cp_index) {
    const u8 *p = (const u8 *)s;
    u64 seen = 0, i;
    for (i = 0; i <= len_bytes;) {
        u8 c;
        u64 step;
        if (seen == cp_index) return i;
        if (i == len_bytes) break;
        c = p[i];
        if (c <= 0x7Fu) step = 1;
        else if (c >= 0xC2u && c <= 0xDFu) step = 2;
        else if (c >= 0xE0u && c <= 0xEFu) step = 3;
        else if (c >= 0xF0u && c <= 0xF4u) step = 4;
        else return (u64)-1;
        i += step;
        seen++;
    }
    return (u64)-1;
}

/* ---------------- Compile time ---------------- */

static u32 peek(const Ctx *x) {
    return (x->pos >= 0 && x->pos < x->pn) ? x->pcp[x->pos] : 0u;
}

static void rerr(Ctx *x, i32 pos, i32 msgid) {
    if (x->bad) return;
    x->bad = 1;
    x->errpos = pos;
    x->errcode = msgid;
}

static RNode *new_node(Ctx *x, i32 op) {
    RNode *n;
    if (x->nn >= RE_MAX_NODES) { rerr(x, x->pos, M_NODES); return (RNode *)0; }
    n = &x->nodes[x->nn++];
    n_zero(n, sizeof(RNode));
    n->op = op;
    n->mn = 1;
    n->mx = 1;
    return n;
}

static i32 emit(Ctx *x, i32 op) {
    i32 idx;
    if (x->plen >= RE_MAX_PROG) { rerr(x, x->pos, M_PROG); return -1; }
    idx = x->plen++;
    n_zero(&x->prog[idx], sizeof(Inst));
    x->prog[idx].op = op;
    return idx;
}

static void cls_add(RClass *c, u32 lo, u32 hi) {
    if (c->nr >= RE_MAX_RANGES) return;
    c->lo[c->nr] = lo;
    c->hi[c->nr] = hi;
    c->nr++;
}
static void cls_add_digit(RClass *c) { cls_add(c, '0', '9'); }
static void cls_add_word(RClass *c) {
    cls_add(c, 'A', 'Z'); cls_add(c, 'a', 'z'); cls_add(c, '0', '9'); cls_add(c, '_', '_');
}
static void cls_add_space(RClass *c) {
    cls_add(c, ' ', ' '); cls_add(c, '\t', '\t'); cls_add(c, '\n', '\n');
    cls_add(c, '\r', '\r'); cls_add(c, '\f', '\f'); cls_add(c, '\v', '\v');
}
static i32 cls_match(const RClass *c, u32 cp) {
    i32 in = 0, i;
    for (i = 0; i < c->nr; i++) {
        if (cp >= c->lo[i] && cp <= c->hi[i]) { in = 1; break; }
    }
    return c->neg ? !in : in;
}
static u32 esc_cp(u32 e) {
    if (e == 'n') return '\n';
    if (e == 't') return '\t';
    if (e == 'r') return '\r';
    if (e == 'f') return '\f';
    if (e == 'v') return '\v';
    if (e == '0') return 0;
    return e;
}

static RNode *p_alt(Ctx *x, i32 depth);
static RNode *p_cat(Ctx *x, i32 depth);
static RNode *p_rep(Ctx *x, i32 depth);

static i32 parse_class(Ctx *x, i32 depth) {
    i32 idx;
    RClass *c;
    i32 closed = 0;
    i32 first = 1;
    (void)depth;

    if (x->ncl >= RE_MAX_CLASSES) { rerr(x, x->pos, M_CLASSES); return -1; }
    idx = x->ncl++;
    c = &x->classes[idx];
    n_zero(c, sizeof(RClass));

    x->pos++; /* '[' */
    if (peek(x) == '^') { c->neg = 1; x->pos++; }

    while (x->pos < x->pn && !x->bad) {
        u32 a = 0, b;
        i32 have_a = 0;

        if (peek(x) == ']' && !first) { x->pos++; closed = 1; break; }
        first = 0;

        if (peek(x) == '\\') {
            u32 e;
            x->pos++;
            e = peek(x);
            if (e == 0) { rerr(x, x->pos, M_CLS_BSLASH); return -1; }
            x->pos++;
            if (e == 'd') { cls_add_digit(c); continue; }
            if (e == 'D') { cls_add_digit(c); continue; }
            if (e == 'w') { cls_add_word(c); continue; }
            if (e == 'W') { cls_add_word(c); continue; }
            if (e == 's') { cls_add_space(c); continue; }
            if (e == 'S') { cls_add_space(c); continue; }
            if (e == 'p' || e == 'P') { rerr(x, x->pos, M_PROPS); return -1; }
            a = esc_cp(e);
            have_a = 1;
        } else {
            a = peek(x);
            x->pos++;
            have_a = 1;
        }

        if (!have_a) break;
        b = a;
        if (peek(x) == '-' && x->pos + 1 < x->pn && x->pcp[x->pos + 1] != ']') {
            x->pos++; /* '-' */
            if (peek(x) == '\\') {
                u32 e;
                x->pos++;
                e = peek(x);
                if (e == 0) { rerr(x, x->pos, M_CLS_BSLASH); return -1; }
                x->pos++;
                b = esc_cp(e);
            } else {
                b = peek(x);
                x->pos++;
            }
            if (b < a) { rerr(x, x->pos, M_CLS_RANGE); return -1; }
        }
        cls_add(c, a, b);
    }

    if (x->bad) return -1;
    if (!closed) { rerr(x, x->pos, M_CLS_RBRACKET); return -1; }
    return idx;
}

static RNode *p_atom(Ctx *x, i32 depth) {
    u32 cp;
    RNode *n;

    if (depth > RE_MAX_NEST) { rerr(x, x->pos, M_NEST); return (RNode *)0; }
    if (x->pos >= x->pn) return new_node(x, N_EMPTY);

    cp = peek(x);

    if (cp == '(') {
        i32 gid;
        RNode *child;
        x->pos++;
        if (peek(x) == '?') { rerr(x, x->pos, M_QLOOK); return (RNode *)0; }
        x->ngroups++;
        if (x->ngroups > RE_MAX_GROUPS) { rerr(x, x->pos, M_GROUPS); return (RNode *)0; }
        gid = x->ngroups;
        child = p_alt(x, depth + 1);
        if (x->bad || child == (RNode *)0) return (RNode *)0;
        if (peek(x) != ')') { rerr(x, x->pos, M_GROUP_CLOSE); return (RNode *)0; }
        x->pos++;
        n = new_node(x, N_GROUP);
        if (!n) return (RNode *)0;
        n->gid = gid;
        n->x = child;
        return n;
    }
    if (cp == '[') {
        i32 ci = parse_class(x, depth + 1);
        if (ci < 0) return (RNode *)0;
        n = new_node(x, N_CLASS);
        if (!n) return (RNode *)0;
        n->cls = ci;
        return n;
    }
    if (cp == '.') { x->pos++; return new_node(x, N_ANY); }
    if (cp == '^') { x->pos++; return new_node(x, N_BOL); }
    if (cp == '$') { x->pos++; return new_node(x, N_EOL); }
    if (cp == '*') { rerr(x, x->pos, M_QSTAR); return (RNode *)0; }
    if (cp == '+') { rerr(x, x->pos, M_QPLUS); return (RNode *)0; }
    if (cp == '?') { rerr(x, x->pos, M_QQUEST); return (RNode *)0; }
    if (cp == '{') { rerr(x, x->pos, M_QBRACE); return (RNode *)0; }

    if (cp == '\\') {
        u32 e;
        x->pos++;
        if (x->pos >= x->pn) { rerr(x, x->pos, M_TRAIL_BSLASH); return (RNode *)0; }
        e = peek(x);
        x->pos++;
        if (e >= '1' && e <= '9') {
            i32 g = (i32)(e - '0');
            if (g > x->ngroups) { rerr(x, x->pos, M_BACKREF); return (RNode *)0; }
            n = new_node(x, N_BACKREF);
            if (!n) return (RNode *)0;
            n->gid = g;
            return n;
        }
        if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
            RClass *c;
            if (x->ncl >= RE_MAX_CLASSES) { rerr(x, x->pos, M_CLASSES); return (RNode *)0; }
            c = &x->classes[x->ncl++];
            n_zero(c, sizeof(RClass));
            if (e == 'd') cls_add_digit(c);
            else if (e == 'w') cls_add_word(c);
            else if (e == 's') cls_add_space(c);
            else if (e == 'D') { cls_add_digit(c); c->neg = 1; }
            else if (e == 'W') { cls_add_word(c); c->neg = 1; }
            else { cls_add_space(c); c->neg = 1; }
            n = new_node(x, N_CLASS);
            if (!n) return (RNode *)0;
            n->cls = x->ncl - 1;
            return n;
        }
        if (e == 'p' || e == 'P') { rerr(x, x->pos, M_PROPS); return (RNode *)0; }
        if (e == 'b' || e == 'B') { rerr(x, x->pos, M_WORDB); return (RNode *)0; }
        n = new_node(x, N_CHAR);
        if (!n) return (RNode *)0;
        n->ch = esc_cp(e);
        return n;
    }

    x->pos++;
    n = new_node(x, N_CHAR);
    if (!n) return (RNode *)0;
    n->ch = cp;
    return n;
}

static i32 parse_brace(Ctx *x, i32 *pmin, i32 *pmax) {
    i32 lo = 0, hi = -1, digits = 0;
    x->pos++; /* '{' */
    while (peek(x) >= '0' && peek(x) <= '9') {
        lo = lo * 10 + (i32)(peek(x) - '0');
        if (lo > 1000) { rerr(x, x->pos, M_BRACE_LO); return 0; }
        x->pos++;
        digits++;
    }
    if (digits == 0) { rerr(x, x->pos, M_BRACE_NOLO); return 0; }

    if (peek(x) == '}') {
        hi = lo;
        x->pos++;
    } else if (peek(x) == ',') {
        i32 hd = 0;
        x->pos++;
        hi = 0;
        while (peek(x) >= '0' && peek(x) <= '9') {
            hi = hi * 10 + (i32)(peek(x) - '0');
            if (hi > 1000) { rerr(x, x->pos, M_BRACE_HI); return 0; }
            x->pos++;
            hd++;
        }
        if (hd == 0) hi = -1;
        if (hi >= 0 && hi < lo) { rerr(x, x->pos, M_BRACE_ORDER); return 0; }
        if (peek(x) != '}') { rerr(x, x->pos, M_BRACE_RBRACE); return 0; }
        x->pos++;
    } else {
        rerr(x, x->pos, M_BRACE_FORM);
        return 0;
    }
    *pmin = lo;
    *pmax = hi;
    return 1;
}

static RNode *p_rep(Ctx *x, i32 depth) {
    RNode *atom = p_atom(x, depth);
    if (!atom || x->bad) return (RNode *)0;

    for (;;) {
        u32 cp = peek(x);
        i32 mn = 1, mx = 1;
        RNode *rep;

        if (cp == '*') { mn = 0; mx = -1; x->pos++; }
        else if (cp == '+') { mn = 1; mx = -1; x->pos++; }
        else if (cp == '?') { mn = 0; mx = 1; x->pos++; }
        else if (cp == '{') {
            if (!parse_brace(x, &mn, &mx)) return (RNode *)0;
        } else break;

        if (atom->op == N_REP) { rerr(x, x->pos, M_REP_AGAIN); return (RNode *)0; }
        if (peek(x) == '?') { rerr(x, x->pos, M_LAZY); return (RNode *)0; }
        rep = new_node(x, N_REP);
        if (!rep) return (RNode *)0;
        rep->mn = mn;
        rep->mx = mx;
        rep->x = atom;
        atom = rep;
    }
    return atom;
}

static RNode *p_cat(Ctx *x, i32 depth) {
    RNode *first = (RNode *)0;
    RNode *last = (RNode *)0;

    while (!x->bad && x->pos < x->pn) {
        u32 cp = peek(x);
        RNode *item;
        RNode *cat;
        if (cp == '|' || cp == ')') break;
        item = p_rep(x, depth);
        if (x->bad || !item) return (RNode *)0;
        if (!first) { first = item; last = item; }
        else {
            cat = new_node(x, N_CAT);
            if (!cat) return (RNode *)0;
            cat->x = last;
            cat->y = item;
            last = cat;
        }
    }
    if (!last) last = new_node(x, N_EMPTY);
    return last;
}

static RNode *p_alt(Ctx *x, i32 depth) {
    RNode *left = p_cat(x, depth);
    if (!left || x->bad) return (RNode *)0;
    while (peek(x) == '|') {
        RNode *right, *alt;
        x->pos++;
        right = p_cat(x, depth);
        if (!right || x->bad) return (RNode *)0;
        alt = new_node(x, N_ALT);
        if (!alt) return (RNode *)0;
        alt->x = left;
        alt->y = right;
        left = alt;
    }
    return left;
}

static i32 comp(Ctx *x, RNode *n) {
    i32 i;
    if (!n || x->bad) return -1;
    switch (n->op) {
    case N_EMPTY:
        return 0;
    case N_CHAR: {
        i32 idx = emit(x, I_CHAR);
        if (idx < 0) return -1;
        x->prog[idx].ch = n->ch;
        return 0;
    }
    case N_ANY: return emit(x, I_ANY) < 0 ? -1 : 0;
    case N_CLASS: {
        i32 idx = emit(x, I_CLASS);
        if (idx < 0) return -1;
        x->prog[idx].cls = n->cls;
        return 0;
    }
    case N_BOL: return emit(x, I_BOL) < 0 ? -1 : 0;
    case N_EOL: return emit(x, I_EOL) < 0 ? -1 : 0;
    case N_BACKREF: {
        i32 idx = emit(x, I_BACKREF);
        if (idx < 0) return -1;
        x->prog[idx].gid = n->gid;
        return 0;
    }
    case N_GROUP: {
        i32 s = emit(x, I_SAVE);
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
        i32 sp = emit(x, I_SPLIT);
        i32 jmp;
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
        for (i = 0; i < n->mn; i++) {
            if (comp(x, n->x) < 0) return -1;
        }
        if (n->mx < 0) {
            i32 l1 = x->plen;
            i32 sp = emit(x, I_SPLIT);
            i32 jmp;
            if (sp < 0) return -1;
            x->prog[sp].a = x->plen;
            if (comp(x, n->x) < 0) return -1;
            jmp = emit(x, I_JMP);
            if (jmp < 0) return -1;
            x->prog[jmp].a = l1;
            x->prog[sp].b = x->plen;
        } else {
            for (i = n->mn; i < n->mx; i++) {
                i32 sp = emit(x, I_SPLIT);
                if (sp < 0) return -1;
                x->prog[sp].a = x->plen;
                if (comp(x, n->x) < 0) return -1;
                x->prog[sp].b = x->plen;
            }
        }
        return 0;
    }
    default:
        rerr(x, x->pos, M_AST);
        return -1;
    }
}

/* pattern -> instruction sequence; return 1 on success */
static i32 re_compile(const char *pdata, u64 plen_bytes, Ctx *x) {
    RNode *root;
    u64 pos = 0;

    n_zero(x, sizeof(Ctx));
    while (pos < plen_bytes) {
        u32 cp;
        u64 next;
        if (x->pn >= RE_MAX_PATTERN_CP) {
            x->errcode = M_PAT_LONG;
            x->bad = 1;
            return 0;
        }
        if (!utf8_decode_at(pdata, plen_bytes, pos, &cp, &next)) {
            x->errcode = M_PAT_UTF8;
            x->bad = 1;
            x->errpos = (i32)pos;
            return 0;
        }
        x->pcp[x->pn++] = cp;
        pos = next;
    }

    root = p_alt(x, 0);
    if (!root || x->bad) return 0;
    if (x->pos < x->pn) { rerr(x, x->pos, M_EXTRA_RPAREN); return 0; }
    if (comp(x, root) < 0) return 0;
    if (emit(x, I_MATCH) < 0) return 0;
    return 1;
}

/* ---------------- Execution ---------------- */

/* 1 match / 0 no match / -1 step limit exceeded or out of memory */
static i32 re_exec(NreApi *api, const Ctx *x, const u32 *t, i32 n, i32 start, i32 *caps, i32 *errmsg) {
    i32 pc = 0, sp = start;
    i64 steps = 0;
    BT *stack;
    u64 sp_n = 0, cap_n = 1 << 14;
    i32 i;

    stack = (BT *)api->alloc(cap_n * sizeof(BT));
    if (!stack) { *errmsg = M_OOM; return -1; }
    for (i = 0; i < 2 * (RE_MAX_GROUPS + 1); i++) caps[i] = -1;

    for (;;) {
        const Inst *in;
        steps++;
        if (steps > RE_MAX_STEPS) {
            *errmsg = M_STEPS;
            api->dealloc(stack);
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
            i32 a = caps[in->gid * 2];
            i32 b = caps[in->gid * 2 + 1];
            i32 len, k;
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
                u64 ncap = cap_n * 2;
                BT *ns;
                if (ncap > RE_MAX_STATES) ncap = RE_MAX_STATES;
                if (cap_n >= RE_MAX_STATES) {
                    *errmsg = M_STATES;
                    api->dealloc(stack);
                    return -1;
                }
                ns = (BT *)api->realloc(stack, ncap * sizeof(BT));
                if (!ns) {
                    *errmsg = M_OOM;
                    api->dealloc(stack);
                    return -1;
                }
                stack = ns;
                cap_n = ncap;
            }
            st.pc = in->b;
            st.sp = sp;
            n_copy(st.cap, caps, sizeof st.cap);
            stack[sp_n++] = st;
            pc = in->a;
            break;
        }
        case I_JMP:
            pc = in->a;
            break;
        case I_MATCH:
            caps[0] = start;
            caps[1] = sp;
            api->dealloc(stack);
            return 1;
        default:
            *errmsg = M_INST;
            api->dealloc(stack);
            return -1;
        }
        continue;

    backtrack:
        if (sp_n == 0) {
            api->dealloc(stack);
            return 0;
        }
        sp_n--;
        pc = stack[sp_n].pc;
        sp = stack[sp_n].sp;
        n_copy(caps, stack[sp_n].cap, sizeof stack[sp_n].cap);
    }
}

/* ---------------- Interop with Siu values ---------------- */

static u32 *decode_text(NreApi *api, const V *s, i32 *out_n) {
    u32 *t;
    u64 pos = 0;
    i32 n = 0;
    const char *data = (const char *)s->a;
    u64 len = (u64)s->b;

    if (len == 0) {
        t = (u32 *)api->alloc(sizeof(u32));
        if (!t) return (u32 *)0;
        *out_n = 0;
        return t;
    }
    t = (u32 *)api->alloc(len * sizeof(u32));
    if (!t) return (u32 *)0;
    while (pos < len) {
        u32 cp;
        u64 next;
        if (!utf8_decode_at(data, len, pos, &cp, &next)) break;
        t[n++] = cp;
        pos = next;
    }
    *out_n = n;
    return t;
}

static V *slice_str(NreApi *api, const V *s, i32 a, i32 b) {
    u64 ba, bb;
    const char *data = (const char *)s->a;
    u64 len = (u64)s->b;

    if (a < 0) a = 0;
    if (b < a) b = a;
    ba = utf8_byte_of_cp(data, len, (u64)a);
    bb = utf8_byte_of_cp(data, len, (u64)b);
    if (ba == (u64)-1 || bb == (u64)-1) return (V *)api->str_new("", 0);
    return (V *)api->str_new(data + ba, bb - ba);
}

/* Build {text,start,end,groups}; return 0 on failure */
static V *build_match(NreApi *api, const V *s, const i32 *caps, i32 ngroups) {
    V *m = (V *)api->map_new();
    V *groups;
    V *textv, *k, *v;
    i32 i;

    if (!m) return (V *)0;

    textv = slice_str(api, s, caps[0], caps[1]);
    if (!textv) return (V *)0;
    k = (V *)api->str_new("text", 4);
    if (!k) return (V *)0;
    api->map_set(m, k, textv);

    k = (V *)api->str_new("start", 5);
    if (!k) return (V *)0;
    v = (V *)api->int_new((i64)caps[0]);
    if (!v) return (V *)0;
    api->map_set(m, k, v);

    k = (V *)api->str_new("end", 3);
    if (!k) return (V *)0;
    v = (V *)api->int_new((i64)caps[1]);
    if (!v) return (V *)0;
    api->map_set(m, k, v);

    groups = (V *)api->list_new();
    if (!groups) return (V *)0;
    for (i = 1; i <= ngroups; i++) {
        V *g;
        if (caps[i * 2] >= 0 && caps[i * 2 + 1] >= 0) {
            g = slice_str(api, s, caps[i * 2], caps[i * 2 + 1]);
        } else {
            g = (V *)api->nil;
        }
        api->list_push(groups, g);
    }
    k = (V *)api->str_new("groups", 6);
    if (!k) return (V *)0;
    api->map_set(m, k, groups);
    return m;
}

/* ---------------- String append buffer ---------------- */

/* ---------------- Entry points ---------------- */

#define FAIL_OR_DIE(api, msgid) do { die(api, (msgid)); } while (0)

static i32 prepare(NreApi *api, const V *pat, Ctx *x, const V *text, u32 **tcps, i32 *tn) {
    if (!re_compile((const char *)pat->a, (u64)pat->b, x)) {
        die_pat(api, x->errcode, x->errpos);
        return 0;
    }
    *tcps = decode_text(api, text, tn);
    if (!*tcps) { die_oom(api); return 0; }
    return 1;
}

static void exec_or_die(NreApi *api, i32 rc, i32 errmsg) {
    if (rc < 0) die(api, errmsg);
}

void *nre_match(NreApi *api, V *pat, V *s) {
    Ctx *x;
    u32 *t = (u32 *)0;
    i32 n = 0, i, rc = 0, errmsg = 0;
    i32 caps[2 * (RE_MAX_GROUPS + 1)];
    V *out;

    x = (Ctx *)api->alloc(sizeof(Ctx));
    if (!x) { die_oom(api); return (void *)0; }
    if (!prepare(api, pat, x, s, &t, &n)) return (void *)0;

    for (i = 0; i <= n; i++) {
        rc = re_exec(api, x, t, n, i, caps, &errmsg);
        if (rc < 0) { api->dealloc(t); exec_or_die(api, rc, errmsg); return (void *)0; }
        if (rc == 1) break;
    }
    api->dealloc(t);
    if (rc != 1) { api->dealloc(x); return (void *)0; }

    out = build_match(api, s, caps, x->ngroups);
    api->dealloc(x);
    return (void *)out;
}

void *nre_find_all(NreApi *api, V *pat, V *s) {
    Ctx *x;
    u32 *t = (u32 *)0;
    i32 n = 0, start = 0, errmsg = 0;
    i32 caps[2 * (RE_MAX_GROUPS + 1)];
    V *out;

    x = (Ctx *)api->alloc(sizeof(Ctx));
    if (!x) { die_oom(api); return (void *)0; }
    if (!prepare(api, pat, x, s, &t, &n)) return (void *)0;

    out = (V *)api->list_new();
    if (!out) { api->dealloc(t); api->dealloc(x); die_oom(api); return (void *)0; }

    while (start <= n) {
        i32 rc = re_exec(api, x, t, n, start, caps, &errmsg);
        V *m;
        if (rc < 0) { api->dealloc(t); api->dealloc(x); exec_or_die(api, rc, errmsg); return (void *)0; }
        if (rc == 0) { start++; continue; }
        m = build_match(api, s, caps, x->ngroups);
        if (!m) { api->dealloc(t); api->dealloc(x); die_oom(api); return (void *)0; }
        api->list_push(out, m);
        if (caps[1] == caps[0]) start = caps[1] + 1;
        else start = caps[1];
    }
    api->dealloc(t);
    api->dealloc(x);
    return (void *)out;
}

/* \1..\9 -> group (empty if it did not participate in the match); everything else copied as-is */
static void append_repl(NreApi *api, Buf *b, const V *repl, const V *src, const i32 *caps) {
    const char *rd = (const char *)repl->a;
    u64 rl = (u64)repl->b;
    const char *sd = (const char *)src->a;
    u64 sl = (u64)src->b;
    u64 i = 0;

    while (i < rl) {
        u8 ch = (u8)rd[i];
        if (ch == '\\' && i + 1 < rl) {
            char d = rd[i + 1];
            if (d >= '1' && d <= '9') {
                i32 g = d - '0';
                if (caps[g * 2] >= 0 && caps[g * 2 + 1] >= 0) {
                    u64 ba = utf8_byte_of_cp(sd, sl, (u64)caps[g * 2]);
                    u64 bb = utf8_byte_of_cp(sd, sl, (u64)caps[g * 2 + 1]);
                    if (ba != (u64)-1 && bb != (u64)-1 && bb >= ba) buf_push(api, b, sd + ba, bb - ba);
                }
                i += 2;
                continue;
            }
        }
        buf_push(api, b, rd + i, 1);
        i++;
    }
}

void *nre_replace(NreApi *api, V *pat, V *s, V *repl) {
    Ctx *x;
    u32 *t = (u32 *)0;
    i32 n = 0, start = 0, last_byte = 0, errmsg = 0;
    i32 caps[2 * (RE_MAX_GROUPS + 1)];
    Buf b;
    const char *sd = (const char *)s->a;
    u64 sl = (u64)s->b;

    x = (Ctx *)api->alloc(sizeof(Ctx));
    if (!x) { die_oom(api); return (void *)0; }
    if (!prepare(api, pat, x, s, &t, &n)) return (void *)0;

    buf_init(&b);
    while (start <= n) {
        i32 rc = re_exec(api, x, t, n, start, caps, &errmsg);
        if (rc < 0) { if (b.p) api->dealloc(b.p); api->dealloc(t); api->dealloc(x); exec_or_die(api, rc, errmsg); return (void *)0; }
        if (rc == 0) {
            if (start < n) {
                u64 ba = utf8_byte_of_cp(sd, sl, (u64)start);
                u64 bb = utf8_byte_of_cp(sd, sl, (u64)start + 1);
                if (ba == (u64)-1 || bb == (u64)-1 || bb > sl) break;
                buf_push(api, &b, sd + ba, bb - ba);
                if (b.bad) { break; }
                last_byte = (i32)bb;
            }
            start++;
            continue;
        }
        {
            u64 b0 = utf8_byte_of_cp(sd, sl, (u64)caps[0]);
            u64 b1;
            if (b0 == (u64)-1) { start++; continue; }
            if (b0 > (u64)last_byte) {
                buf_push(api, &b, sd + last_byte, b0 - (u64)last_byte);
                if (b.bad) break;
            }
            append_repl(api, &b, repl, s, caps);
            if (b.bad) break;
            b1 = utf8_byte_of_cp(sd, sl, (u64)caps[1]);
            if (b1 == (u64)-1) b1 = sl;
            last_byte = (i32)b1;
        }
        if (caps[1] == caps[0]) {
            if (caps[1] < n) {
                u64 ba = utf8_byte_of_cp(sd, sl, (u64)caps[1]);
                u64 bb = utf8_byte_of_cp(sd, sl, (u64)caps[1] + 1);
                if (ba == (u64)-1 || bb == (u64)-1 || bb > sl) break;
                buf_push(api, &b, sd + ba, bb - ba);
                if (b.bad) break;
                last_byte = (i32)bb;
                start = caps[1] + 1;
            } else {
                start = n + 1;
            }
        } else {
            start = caps[1];
        }
    }
    if (!b.bad && last_byte < (i32)sl) buf_push(api, &b, sd + last_byte, sl - (u64)last_byte);
    if (b.bad) {
        if (b.p) api->dealloc(b.p);
        api->dealloc(t);
        api->dealloc(x);
        die_oom(api);
        return (void *)0;
    }
    api->dealloc(t);
    api->dealloc(x);
    {
        V *r = (V *)api->str_new(b.p ? b.p : "", b.len);
        if (b.p) api->dealloc(b.p);
        if (!r) { die_oom(api); return (void *)0; }
        return (void *)r;
    }
}

i64 nre_test(NreApi *api, V *pat, V *s) {
    Ctx *x;
    u32 *t = (u32 *)0;
    i32 n = 0, i, errmsg = 0;
    i32 caps[2 * (RE_MAX_GROUPS + 1)];

    x = (Ctx *)api->alloc(sizeof(Ctx));
    if (!x) { die_oom(api); return -1; }
    if (!prepare(api, pat, x, s, &t, &n)) return -1;

    for (i = 0; i <= n; i++) {
        i32 rc = re_exec(api, x, t, n, i, caps, &errmsg);
        if (rc < 0) { api->dealloc(t); api->dealloc(x); exec_or_die(api, rc, errmsg); return -1; }
        if (rc == 1) { api->dealloc(t); api->dealloc(x); return 1; }
    }
    api->dealloc(t);
    api->dealloc(x);
    return 0;
}