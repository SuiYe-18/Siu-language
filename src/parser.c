/* Siu parsing: recursive descent, strictly following the docs/02 section 4
 * EBNF. Newline/semicolon rules follow docs/02 section 2.6; error recovery
 * guarantees multiple diagnostics are reported in one pass.
 */
#include "parser.h"
#include "errors.h"
#include "utf8.h"

#include <string.h>
#include <stdio.h>

#define SIU_MAX_DEPTH 256

typedef struct Parser {
    AstArena  *ar;
    Lexer     *lx;
    Token      cur;
    Token      prev;
    DiagList  *diags;
    StrPool   *pool;
    const char *src;
    int        depth;
} Parser;

/* Local node list (temporary; eventually copied into the arena) */
typedef struct { Node **p; int n; int cap; } NL;

static void nl_push(Parser *p, NL *l, Node *nd) {
    (void)p;
    if (!nd) return;
    if (l->n >= l->cap) {
        int nc = l->cap < 8 ? 8 : l->cap * 2;
        Node **np = (Node **)siu_realloc(l->p, (size_t)nc * sizeof(Node *));
        if (!np) return;
        l->p = np; l->cap = nc;
    }
    l->p[l->n++] = nd;
}
static Node **nl_finish(Parser *p, NL *l, int *outn) {
    *outn = l->n;
    Node **arr = ast_items_new(p->ar, (size_t)(l->n == 0 ? 1 : l->n));
    if (!arr) { siu_free(l->p); return NULL; }
    for (int i = 0; i < l->n; i++) arr[i] = l->p[i];
    siu_free(l->p);
    return arr;
}

/* ---------- Basics ---------- */

static void advance(Parser *p) {
    p->prev = p->cur;
    p->cur = lexer_next(p->lx);
}
static bool at_end(Parser *p) { return p->cur.kind == TK_EOF; }

static void skip_newlines(Parser *p) {
    while (p->cur.kind == TK_NEWLINE) advance(p);
}

static Span merge_span(Span a, Span b) {
    return span_make(a.file, a.line, a.col, b.end_line, b.end_col);
}

static bool byte_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static const char *intern_ident(Parser *p, const Token *t) {
    const char *s = t->text;
    if (!s) return "";
    size_t n = 0;
    while (byte_alnum(s[n])) n++;
    return sp_intern_len(p->pool, s, n);
}

/* Binary operators that may not start a statement (unary - / not / ! / ~ are allowed) */
static bool is_stm_binop(TokenKind k) {
    switch (k) {
        case TK_PLUS: case TK_STAR: case TK_SLASH: case TK_PERCENT:
        case TK_DOTDOT: case TK_EQ: case TK_NE:
        case TK_LT: case TK_LE: case TK_GT: case TK_GE:
        case TK_AND: case TK_OR:
        case TK_BITAND: case TK_BITOR: case TK_BXOR:
        case TK_SHL: case TK_SHR:
            return true;
        default:
            return false;
    }
}

/* These appear where an identifier is expected -> E0207 */
static bool is_reserved(TokenKind k) {
    switch (k) {
        case TK_LET: case TK_FN: case TK_IF: case TK_ELSE: case TK_WHILE:
        case TK_FOR: case TK_IN: case TK_RETURN: case TK_BREAK: case TK_CONTINUE:
        case TK_IMPORT: case TK_EXPORT: case TK_AS:
        case TK_TRUE: case TK_FALSE: case TK_NIL: case TK_AND: case TK_OR: case TK_NOT:
            return true;
        default:
            return false;
    }
}

/* Tokens that may start a statement. Block/program-level error-recovery
 * "synchronization" must stop when it reaches such a token; otherwise the
 * next valid statement would be swallowed as an intermediate token (regression:
 * an else bound to an if{} followed by a newline would eat the if statement
 * right after it). */
static bool starts_stmt(TokenKind k) {
    switch (k) {
        case TK_LET: case TK_FN: case TK_IF: case TK_WHILE: case TK_FOR:
        case TK_RETURN: case TK_BREAK: case TK_CONTINUE: case TK_IMPORT:
        case TK_EXPORT: case TK_LBRACE: case TK_IDENT: case TK_INT: case TK_FLOAT:
        case TK_STR: case TK_TRUE: case TK_FALSE: case TK_NIL: case TK_LPAREN:
        case TK_LBRACKET: case TK_MINUS: case TK_NOT: case TK_BANG: case TK_BNOT:
        case TK_EOF:
            return true;
        default:
            return false;
    }
}

/* ---------- Diagnostic helpers ---------- */

static void err_expected(Parser *p, const char *what) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0202,
                           "Expected \"%s\", but found \"%s\"", what, token_display(&p->cur));
    if (d) diag_primary(d, p->cur.span, NULL);
}
static void err_eof_close(Parser *p, Span open, const char *close_text) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0205,
                           "Unclosed bracket (missing \"%s\")", close_text);
    if (d) {
        diag_primary(d, p->cur.span, NULL);
        diag_secondary(d, open, "Opened here and not closed");
        diag_help(d, "Add \"%s\"", close_text);
    }
}
/* Expect a closing bracket; EOF goes through E0205, anything else through E0202 */
static bool expect_close(Parser *p, TokenKind k, Span open, const char *what, const char *close_text) {
    if (p->cur.kind == k) { advance(p); return true; }
    if (at_end(p)) err_eof_close(p, open, close_text);
    else err_expected(p, what);
    return false;
}
static void err_depth(Parser *p) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0203,
                           "Nested structure too deep (more than %d levels)", SIU_MAX_DEPTH);
    if (d) {
        diag_primary(d, p->cur.span, NULL);
        diag_help(d, "Split the expression into intermediate variables to reduce bracket/block nesting depth");
    }
}

/* Expect an identifier; reserved words -> E0207 */
static const char *expect_ident(Parser *p, const char *what) {
    if (p->cur.kind == TK_IDENT) {
        const char *name = intern_ident(p, &p->cur);
        advance(p);
        return name;
    }
    if (is_reserved(p->cur.kind)) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0207,
                               "\"%s\" is a reserved word and cannot be used as a variable name", token_display(&p->cur));
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "Choose a different name, for example add _x at the end");
        }
    } else {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0202,
                               "Expected %s, but found \"%s\"", what, token_display(&p->cur));
        if (d) diag_primary(d, p->cur.span, NULL);
    }
    advance(p);
    return "";
}

/* ---------- Forward declarations ---------- */
static Node *parse_stmt(Parser *p);
static Node *parse_expr(Parser *p);
static Node *parse_block(Parser *p);

/* ---------- Expressions ---------- */

static Node *parse_or(Parser *p);

static Node *make_binary(Parser *p, Span start, TokenKind op, Node *l, Node *r) {
    Node *n = ast_new(p->ar, N_BINARY, start);
    if (!n) return r;
    n->op = op; n->a = l; n->b = r;
    n->span = merge_span(start, p->prev.span);
    return n;
}

static Node *parse_expr(Parser *p) { return parse_or(p); }
static Node *parse_and(Parser *p);
static Node *parse_bitor(Parser *p);
static Node *parse_bitxor(Parser *p);
static Node *parse_bitand(Parser *p);
static Node *parse_not(Parser *p);
static Node *parse_equality(Parser *p);
static Node *parse_comparison(Parser *p);
static Node *parse_shift(Parser *p);
static Node *parse_additive(Parser *p);
static Node *parse_multiplicative(Parser *p);
static Node *parse_unary(Parser *p);
static Node *parse_postfix(Parser *p);
static Node *parse_primary(Parser *p);

static Node *parse_or(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_and(p);
    while (p->cur.kind == TK_OR) {
        TokenKind op = p->cur.kind;
        advance(p);
        skip_newlines(p);
        Node *r = parse_and(p);
        Node *n = make_binary(p, start, op, l, r);
        l = n;
    }
    return l;
}
static Node *parse_and(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_bitor(p);
    while (p->cur.kind == TK_AND) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_bitor(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
/* Precedence (docs/02 section 3.6, low to high): and -> | -> ^ -> & -> not.
 * All binary operators are left-associative; the right operand of each level
 * descends to the next level. */
static Node *parse_bitor(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_bitxor(p);
    while (p->cur.kind == TK_BITOR) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_bitxor(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_bitxor(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_bitand(p);
    while (p->cur.kind == TK_BXOR) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_bitand(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_bitand(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_not(p);
    while (p->cur.kind == TK_BITAND) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_not(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_not(Parser *p) {
    Span start = p->cur.span;
    if (p->cur.kind == TK_NOT || p->cur.kind == TK_BANG) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *e = parse_not(p);
        Node *n = ast_new(p->ar, N_UNARY, start);
        if (n) { n->op = op; n->a = e; n->span = merge_span(start, p->prev.span); }
        return n ? n : e;
    }
    return parse_equality(p);
}
static Node *parse_equality(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_comparison(p);
    while (p->cur.kind == TK_EQ || p->cur.kind == TK_NE) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_comparison(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_comparison(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_shift(p);
    while (p->cur.kind == TK_LT || p->cur.kind == TK_LE ||
           p->cur.kind == TK_GT || p->cur.kind == TK_GE) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_shift(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
/* Shift << >>: tighter than comparison, looser than + - .. (docs/02 section 3.6); left-associative. */
static Node *parse_shift(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_additive(p);
    while (p->cur.kind == TK_SHL || p->cur.kind == TK_SHR) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_additive(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_additive(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_multiplicative(p);
    while (p->cur.kind == TK_PLUS || p->cur.kind == TK_MINUS || p->cur.kind == TK_DOTDOT) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_multiplicative(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_multiplicative(Parser *p) {
    Span start = p->cur.span;
    Node *l = parse_unary(p);
    while (p->cur.kind == TK_STAR || p->cur.kind == TK_SLASH || p->cur.kind == TK_PERCENT) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *r = parse_unary(p);
        l = make_binary(p, start, op, l, r);
    }
    return l;
}
static Node *parse_unary(Parser *p) {
    Span start = p->cur.span;
    if (p->cur.kind == TK_MINUS || p->cur.kind == TK_BNOT) {
        TokenKind op = p->cur.kind;
        advance(p); skip_newlines(p);
        Node *e = parse_unary(p);
        Node *n = ast_new(p->ar, N_UNARY, start);
        if (n) { n->op = op; n->a = e; n->span = merge_span(start, p->prev.span); }
        return n ? n : e;
    }
    return parse_postfix(p);
}

static Node *parse_list_lit(Parser *p);
static Node *parse_map_lit(Parser *p);
static Node *parse_fn_expr(Parser *p);

static Node *parse_postfix(Parser *p) {
    Node *e = parse_primary(p);
    for (;;) {
        if (p->cur.kind == TK_LPAREN) {
            Span start = e->span;
            advance(p); /* ( */
            skip_newlines(p);
            NL args = {0};
            if (p->cur.kind != TK_RPAREN) {
                for (;;) {
                    Node *a = parse_expr(p);
                    nl_push(p, &args, a);
                    if (p->cur.kind == TK_COMMA) { advance(p); skip_newlines(p); continue; }
                    break;
                }
            }
            expect_close(p, TK_RPAREN, start, "closing )", ")");
            int n = 0;
            Node **items = nl_finish(p, &args, &n);
            Node *call = ast_new(p->ar, N_CALL, start);
            if (call) {
                call->a = e; call->items = items; call->nitems = n;
                call->span = merge_span(start, p->prev.span);
            }
            e = call ? call : e;
        } else if (p->cur.kind == TK_LBRACKET) {
            Span start = e->span;
            advance(p);
            skip_newlines(p);
            Node *idx = parse_expr(p);
            expect_close(p, TK_RBRACKET, start, "closing ]", "]");
            Node *n = ast_new(p->ar, N_INDEX, start);
            if (n) {
                n->a = e; n->b = idx;
                n->span = merge_span(start, p->prev.span);
            }
            e = n ? n : e;
        } else if (p->cur.kind == TK_DOT) {
            Span start = e->span;
            advance(p);
            const char *name = expect_ident(p, "field name");
            Node *n = ast_new(p->ar, N_FIELD, start);
            if (n) {
                n->a = e; n->name = name;
                n->span = merge_span(start, p->prev.span);
            }
            e = n ? n : e;
        } else {
            break;
        }
    }
    return e;
}

static Node *parse_primary(Parser *p) {
    Token t = p->cur;
    Span start = t.span;
    switch (t.kind) {
        case TK_INT: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = v_int(t.value.as.i);
            return n;
        }
        case TK_FLOAT: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = v_float(t.value.as.f);
            return n;
        }
        case TK_STR: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = t.value;
            return n;
        }
        case TK_TRUE: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = v_bool(true);
            return n;
        }
        case TK_FALSE: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = v_bool(false);
            return n;
        }
        case TK_NIL: {
            advance(p);
            Node *n = ast_new(p->ar, N_LITERAL, start);
            if (n) n->lit = v_nil();
            return n;
        }
        case TK_IDENT: {
            const char *name = intern_ident(p, &t);
            advance(p);
            Node *n = ast_new(p->ar, N_IDENT, start);
            if (n) n->name = name;
            return n;
        }
        case TK_LPAREN: {
            p->depth++;
            if (p->depth > SIU_MAX_DEPTH) { err_depth(p); p->depth--; return ast_new(p->ar, N_LITERAL, start); }
            advance(p);
            skip_newlines(p);
            Node *e = parse_expr(p);
            skip_newlines(p); /* Newlines inside brackets are allowed (section 2.6 rule 3): a newline may appear after the expression before ) */
            expect_close(p, TK_RPAREN, start, "closing )", ")");
            p->depth--;
            return e;
        }
        case TK_LBRACKET:
            return parse_list_lit(p);
        case TK_LBRACE:
            return parse_map_lit(p);
        case TK_FN:
            return parse_fn_expr(p);
        case TK_ERROR:
            advance(p);
            return ast_new(p->ar, N_LITERAL, start);
        default: {
            Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0201,
                                   "\"%s\" should not appear here", token_display(&t));
            if (d) diag_primary(d, t.span, NULL);
            advance(p);
            return ast_new(p->ar, N_LITERAL, start);
        }
    }
}

static Node *parse_list_lit(Parser *p) {
    Span start = p->cur.span;
    p->depth++;
    if (p->depth > SIU_MAX_DEPTH) { err_depth(p); p->depth--; return ast_new(p->ar, N_LITERAL, start); }
    advance(p); /* [ */
    skip_newlines(p);
    NL items = {0};
    if (p->cur.kind != TK_RBRACKET) {
        for (;;) {
            Node *e = parse_expr(p);
            nl_push(p, &items, e);
            if (p->cur.kind == TK_COMMA) { advance(p); skip_newlines(p); if (p->cur.kind == TK_RBRACKET) break; continue; }
            break;
        }
    }
    skip_newlines(p); /* Newlines inside brackets are allowed (section 2.6 rule 3): a newline may appear after the last item before ] */
    expect_close(p, TK_RBRACKET, start, "closing ]", "]");
    p->depth--;
    int n = 0;
    Node **arr = nl_finish(p, &items, &n);
    Node *lst = ast_new(p->ar, N_LIST_LIT, start);
    if (lst) { lst->items = arr; lst->nitems = n; lst->span = merge_span(start, p->prev.span); }
    return lst ? lst : ast_new(p->ar, N_LITERAL, start);
}

static Node *parse_map_lit(Parser *p) {
    Span start = p->cur.span;
    p->depth++;
    if (p->depth > SIU_MAX_DEPTH) { err_depth(p); p->depth--; return ast_new(p->ar, N_LITERAL, start); }
    advance(p); /* { */
    skip_newlines(p);

    if (p->cur.kind == TK_RBRACE) {
        advance(p);
        p->depth--;
        Node *n = ast_new(p->ar, N_MAP_LIT, start);
        if (n) { n->items = ast_items_new(p->ar, 0); n->nitems = 0; n->span = merge_span(start, p->prev.span); }
        return n ? n : ast_new(p->ar, N_LITERAL, start);
    }

    /* A non-map { in expression position -> E0211 bare block */
    if (p->cur.kind != TK_IDENT && p->cur.kind != TK_STR) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0211,
                               "Code block \"{}\" is not an expression");
        if (d) {
            diag_primary(d, start, NULL);
            diag_help(d, "Define a function value with fn () { ... }");
        }
        /* Panic recovery: skip to the matching } */
        int depth = 1;
        while (!at_end(p) && depth > 0) {
            if (p->cur.kind == TK_LBRACE) depth++;
            else if (p->cur.kind == TK_RBRACE) depth--;
            if (depth > 0) advance(p);
        }
        if (p->cur.kind == TK_RBRACE) advance(p);
        p->depth--;
        return ast_new(p->ar, N_LITERAL, start);
    }

    NL kv = {0};
    for (;;) {
        Node *key = NULL;
        if (p->cur.kind == TK_STR) {
            Value v = p->cur.value;
            Span ksp = p->cur.span;   /* The key span must point at the string itself, not at '{' */
            advance(p);
            key = ast_new(p->ar, N_LITERAL, ksp);
            if (key) { key->lit = v; }
        } else if (p->cur.kind == TK_IDENT) {
            const char *name = intern_ident(p, &p->cur);
            Span ksp = p->cur.span;
            advance(p);
            key = ast_new(p->ar, N_LITERAL, ksp);
            if (key) key->lit = v_str(name ? name : "");
        } else {
            Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0212,
                                   "Map keys must be strings or identifiers");
            if (d) {
                diag_primary(d, p->cur.span, NULL);
                diag_help(d, "Write \"key\": value or key: value");
            }
            advance(p);
            key = ast_new(p->ar, N_LITERAL, start);
        }
        nl_push(p, &kv, key);

        if (p->cur.kind != TK_COLON) err_expected(p, "colon :");
        else advance(p);
        skip_newlines(p);
        Node *val = parse_expr(p);
        nl_push(p, &kv, val);

        if (p->cur.kind == TK_COMMA) {
            advance(p); skip_newlines(p);
            if (p->cur.kind == TK_RBRACE) break;
            if (at_end(p)) break;
            continue;
        }
        break;
    }
    skip_newlines(p); /* Newlines inside brackets are allowed (section 2.6 rule 3): a newline may appear after the last item before } */
    expect_close(p, TK_RBRACE, start, "closing }", "}");
    p->depth--;
    int n = 0;
    Node **arr = nl_finish(p, &kv, &n);
    Node *mp = ast_new(p->ar, N_MAP_LIT, start);
    if (mp) { mp->items = arr; mp->nitems = n; mp->span = merge_span(start, p->prev.span); }
    return mp ? mp : ast_new(p->ar, N_LITERAL, start);
}

/* Function parameter list; ends at ). The number of parameter nodes is written to outn */
static Node **parse_params(Parser *p, int *outn) {
    NL ps = {0};
    skip_newlines(p);
    if (p->cur.kind == TK_RPAREN) { *outn = 0; return ast_items_new(p->ar, 0); }
    for (;;) {
        const char *name = expect_ident(p, "parameter name");
        Span ksp = p->prev.span;
        for (int i = 0; i < ps.n; i++) {
            if (ps.p[i]->name && strcmp(ps.p[i]->name, name) == 0) {
                Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0206,
                                       "Parameter \"%s\" is duplicated", name);
                if (d) diag_primary(d, ksp, NULL);
                break;
            }
        }
        Node *pn = ast_new(p->ar, N_IDENT, ksp);
        if (pn) pn->name = name;
        nl_push(p, &ps, pn);
        if (p->cur.kind == TK_COMMA) { advance(p); skip_newlines(p); continue; }
        break;
    }
    return nl_finish(p, &ps, outn);
}

static Node *parse_fn_expr(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* fn */
    if (p->cur.kind != TK_LPAREN) { err_expected(p, "parameter list ("); }
    else advance(p);
    int nparams = 0;
    Node **params = parse_params(p, &nparams);
    expect_close(p, TK_RPAREN, start, "closing )", ")");
    skip_newlines(p); /* The function body may be preceded by a newline before { */
    Node *body = parse_block(p);
    Node *n = ast_new(p->ar, N_FN_EXPR, start);
    if (n) {
        n->items = params; n->nitems = nparams; n->b = body;
        n->span = merge_span(start, p->prev.span);
    }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

/* ---------- Statements ---------- */

static Node *parse_let(Parser *p, bool exported) {
    Span start = p->cur.span;
    advance(p); /* let */
    const char *name = expect_ident(p, "variable name");
    if (p->cur.kind != TK_ASSIGN) err_expected(p, "assignment =");
    else advance(p);
    skip_newlines(p);
    Node *val = parse_expr(p);
    Node *n = ast_new(p->ar, N_LET, start);
    if (n) {
        n->name = name; n->a = val; n->flag = exported;
        n->span = merge_span(start, p->prev.span);
    }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

static Node *parse_fn_decl(Parser *p, bool exported) {
    Span start = p->cur.span;
    advance(p); /* fn */
    if (p->cur.kind == TK_LPAREN) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0209,
                               "Missing function name after fn");
        if (d) {
            diag_primary(d, start, NULL);
            diag_help(d, "Write an anonymous function as let f = fn (param) { ... }");
        }
        /* Panic recovery: consume the parameter list and function body */
        advance(p); /* ( */
        int dummy = 0;
        (void)parse_params(p, &dummy);
        expect_close(p, TK_RPAREN, start, ")", ")");
        (void)parse_block(p);
        return ast_new(p->ar, N_LITERAL, start);
    }
    const char *name = expect_ident(p, "function name");
    if (p->cur.kind != TK_LPAREN) err_expected(p, "parameter list (");
    else advance(p);
    int nparams = 0;
    Node **params = parse_params(p, &nparams);
    expect_close(p, TK_RPAREN, start, "closing )", ")");
    skip_newlines(p); /* docs/02 section 2.6: the function body is part of the statement, so a newline before { is allowed */
    Node *body = parse_block(p);
    Node *n = ast_new(p->ar, N_FN_DECL, start);
    if (n) {
        n->name = name; n->items = params; n->nitems = nparams;
        n->b = body; n->flag = exported;
        n->span = merge_span(start, p->prev.span);
    }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

static Node *parse_if(Parser *p) {
    Span start = p->cur.span;
    advance(p); /* if */
    skip_newlines(p);
    Node *cond = parse_expr(p);
    skip_newlines(p);
    Node *thenb = parse_block(p);
    Node *n = ast_new(p->ar, N_IF, start);
    if (!n) return thenb;
    n->a = cond; n->b = thenb;
    skip_newlines(p); /* docs/02 section 2.6: else cannot start a new statement; after a newline it still binds to this if */
    if (p->cur.kind == TK_ELSE) {
        advance(p);
        skip_newlines(p);
        if (p->cur.kind == TK_IF) {
            n->c = parse_if(p);
        } else if (p->cur.kind == TK_LBRACE) {
            n->c = parse_block(p);
        } else if (!at_end(p)) {
            err_expected(p, "an if or code block after else");
        }
    }
    n->span = merge_span(start, p->prev.span);
    return n;
}

static Node *parse_while(Parser *p) {
    Span start = p->cur.span;
    advance(p);
    skip_newlines(p);
    Node *cond = parse_expr(p);
    skip_newlines(p);
    Node *body = parse_block(p);
    Node *n = ast_new(p->ar, N_WHILE, start);
    if (n) { n->a = cond; n->b = body; n->span = merge_span(start, p->prev.span); }
    return n ? n : body;
}

static Node *parse_for(Parser *p) {
    Span start = p->cur.span;
    advance(p);
    skip_newlines(p);
    const char *name = expect_ident(p, "loop variable name");
    if (p->cur.kind != TK_IN) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0208,
                               "for loop is missing \"in\"");
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "Write for variable in iterable { ... }");
        }
        if (p->cur.kind == TK_IDENT) advance(p);
    } else {
        advance(p);
    }
    skip_newlines(p);
    Node *iter = parse_expr(p);
    skip_newlines(p);
    Node *body = parse_block(p);
    Node *n = ast_new(p->ar, N_FOR, start);
    if (n) { n->name = name; n->a = iter; n->b = body; n->span = merge_span(start, p->prev.span); }
    return n ? n : body;
}

static Node *parse_return(Parser *p) {
    Span start = p->cur.span;
    advance(p);
    /* docs/02 section 2.6: a newline terminates a statement at a statement
     * boundary. "return" is not in the continuation exception list
     * (binary operators / commas / = / ( / [ / {), so a newline after return
     * means an empty return; do not skip_newlines, otherwise the next line would
     * be mistaken for the return value (for example return\n42). */
    Node *val = NULL;
    if (p->cur.kind != TK_NEWLINE && p->cur.kind != TK_SEMI &&
        p->cur.kind != TK_RBRACE && !at_end(p)) {
        val = parse_expr(p);
    }
    Node *n = ast_new(p->ar, N_RETURN, start);
    if (n) { n->a = val; n->span = merge_span(start, p->prev.span); }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

static Node *parse_import(Parser *p) {
    Span start = p->cur.span;
    advance(p);
    skip_newlines(p);
    Node *pathlit = NULL;
    const char *name = NULL;
    bool builtin = false;

    if (p->cur.kind == TK_STR) {
        Value v = p->cur.value;
        advance(p);
        pathlit = ast_new(p->ar, N_LITERAL, start);
        if (pathlit) pathlit->lit = v;
        if (p->cur.kind == TK_AS) {
            advance(p);
            name = expect_ident(p, "alias");
        }
    } else if (p->cur.kind == TK_IDENT) {
        const char *modname = intern_ident(p, &p->cur);
        Span ksp = p->cur.span;
        advance(p);
        builtin = true;
        pathlit = ast_new(p->ar, N_LITERAL, ksp);
        if (pathlit) pathlit->lit = v_str(modname ? modname : "");
        name = modname;
        if (p->cur.kind == TK_AS) {
            advance(p);
            name = expect_ident(p, "alias");
        }
    } else {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0213,
                               "After import only a string path or a built-in module name is allowed");
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "For example import \"lib/util.siu\" or import math");
        }
        return ast_new(p->ar, N_LITERAL, start);
    }
    Node *n = ast_new(p->ar, N_IMPORT, start);
    if (n) { n->name = name; n->a = pathlit; n->flag = builtin; n->span = merge_span(start, p->prev.span); }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

static Node *parse_export(Parser *p) {
    Span start = p->cur.span;
    advance(p);
    skip_newlines(p);
    Node *inner = NULL;
    if (p->cur.kind == TK_FN) inner = parse_fn_decl(p, true);
    else if (p->cur.kind == TK_LET) inner = parse_let(p, true);
    else if (p->cur.kind == TK_EOF) {
        /* Keep inner empty: the resolver reports E0308 (export missing a target) */
    } else {
        /* Do not emit E0202: keep parsing the following statement/expression and
         * wrap it in N_EXPORT, letting the resolver report E0308 in the N_EXPORT
         * branch (export may only be applied to fn/let). */
        inner = parse_stmt(p);
    }
    Node *n = ast_new(p->ar, N_EXPORT, start);
    if (n) { n->a = inner; n->span = merge_span(start, p->prev.span); }
    return n ? n : (inner ? inner : ast_new(p->ar, N_LITERAL, start));
}

static Node *parse_expr_or_assign(Parser *p) {
    Node *e = parse_expr(p);
    if (p->cur.kind == TK_ASSIGN) {
        advance(p);
        skip_newlines(p);
        Node *rhs = parse_expr(p);
        if (e->kind != N_IDENT && e->kind != N_INDEX && e->kind != N_FIELD) {
            Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0204,
                                   "This expression cannot be assigned to");
            if (d) {
                diag_primary(d, e->span, NULL);
                diag_help(d, "Only variables, indices, and fields may be assigned to");
            }
        }
        Node *n = ast_new(p->ar, N_ASSIGN, e->span);
        if (n) {
            n->a = e; n->b = rhs;
            n->span = merge_span(e->span, p->prev.span);
        }
        return n ? n : rhs;
    }
    Node *n = ast_new(p->ar, N_EXPR_STMT, e->span);
    if (n) { n->a = e; n->span = e->span; }
    return n ? n : e;
}

static Node *parse_block(Parser *p) {
    Span start = p->cur.span;
    if (p->cur.kind != TK_LBRACE) {
        err_expected(p, "code block {");
        return ast_new(p->ar, N_BLOCK, start);
    }
    p->depth++;
    if (p->depth > SIU_MAX_DEPTH) { err_depth(p); p->depth--; advance(p); return ast_new(p->ar, N_BLOCK, start); }
    advance(p); /* { */
    NL items = {0};
    skip_newlines(p);
    while (p->cur.kind != TK_RBRACE && !at_end(p)) {
        Node *s = parse_stmt(p);
        nl_push(p, &items, s);
        /* Synchronize to the statement boundary after an error/statement; stop at the next statement start, do not swallow it */
        while (!at_end(p) && p->cur.kind != TK_NEWLINE &&
               p->cur.kind != TK_SEMI && p->cur.kind != TK_RBRACE &&
               !starts_stmt(p->cur.kind)) {
            advance(p);
        }
        if (p->cur.kind == TK_NEWLINE || p->cur.kind == TK_SEMI) advance(p);
        skip_newlines(p);
    }
    if (p->cur.kind == TK_RBRACE) advance(p);
    else err_eof_close(p, start, "}");
    p->depth--;
    int n = 0;
    Node **arr = nl_finish(p, &items, &n);
    Node *blk = ast_new(p->ar, N_BLOCK, start);
    if (blk) { blk->items = arr; blk->nitems = n; blk->span = merge_span(start, p->prev.span); }
    return blk ? blk : ast_new(p->ar, N_BLOCK, start);
}

static Node *parse_stmt(Parser *p) {
    switch (p->cur.kind) {
        case TK_LET:          return parse_let(p, false);
        case TK_FN:           return parse_fn_decl(p, false);
        case TK_IF:           return parse_if(p);
        case TK_WHILE:        return parse_while(p);
        case TK_FOR:          return parse_for(p);
        case TK_RETURN:       return parse_return(p);
        case TK_BREAK: {
            Span s = p->cur.span; advance(p);
            Node *n = ast_new(p->ar, N_BREAK, s); return n ? n : ast_new(p->ar, N_LITERAL, s);
        }
        case TK_CONTINUE: {
            Span s = p->cur.span; advance(p);
            Node *n = ast_new(p->ar, N_CONTINUE, s); return n ? n : ast_new(p->ar, N_LITERAL, s);
        }
        case TK_IMPORT:       return parse_import(p);
        case TK_EXPORT:       return parse_export(p);
        case TK_LBRACE:       return parse_block(p);
        case TK_EOF:          return NULL;
        default:
            break;
    }
    if (is_stm_binop(p->cur.kind)) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0210,
                               "A statement may not start with \"%s\"", token_display(&p->cur));
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "Move \"%s\" to the end of the previous line, or merge it into one statement", token_display(&p->cur));
        }
        advance(p);
        return NULL;
    }
    if (p->cur.kind == TK_ERROR) { advance(p); return NULL; }
    return parse_expr_or_assign(p);
}

/* ---------- Entry point ---------- */

Node *parse_program(AstArena *ar, const char *file, const char *src, size_t len,
                    DiagList *diags, SourceSet *sources, StrPool *pool) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.ar = ar;
    p.diags = diags;
    p.pool = pool;
    p.src = src;

    p.lx = lexer_new(file, src, len, diags, sources);
    p.cur = lexer_next(p.lx);

    Node *prog = ast_new(ar, N_PROGRAM, span_none());
    NL items = {0};

    while (!at_end(&p)) {
        skip_newlines(&p);
        if (at_end(&p)) break;
        Node *s = parse_stmt(&p);
        nl_push(&p, &items, s);
        while (!at_end(&p) && p.cur.kind != TK_NEWLINE &&
               p.cur.kind != TK_SEMI && p.cur.kind != TK_RBRACE &&
               !starts_stmt(p.cur.kind)) {
            advance(&p);
        }
        if (p.cur.kind == TK_NEWLINE || p.cur.kind == TK_SEMI) advance(&p);
    }

    int n = 0;
    Node **arr = nl_finish(&p, &items, &n);
    if (prog) {
        prog->items = arr;
        prog->nitems = n;
    }
    lexer_free(p.lx);
    return prog ? prog : ast_new(ar, N_PROGRAM, span_none());
}
