/* Siu 语法分析：递归下降，严格按 docs/02 §4 EBNF。
 * 换行/分号规则按 docs/02 §2.6；错误恢复保证一次报告多条。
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

/* 局部节点列表（临时，最终拷进 arena） */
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

/* ---------- 基础 ---------- */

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

/* 语句开头不允许出现的二元运算符（一元 - / not / ! / ~ 允许） */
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

/* 期望标识符位置遇到这些 → E0207 */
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

/* 能作为一条语句开头的 token。块/程序级的错误恢复"同步"在遇到这类 token 时
 * 必须停下，否则会把下一条合法语句当成中间 token 吞掉（回归：if{} 后换行的 else
 * 绑定会吃掉紧随其后的 if 语句）。 */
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

/* ---------- 诊断助手 ---------- */

static void err_expected(Parser *p, const char *what) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0202,
                           "期望 \"%s\"，却遇到 \"%s\"", what, token_display(&p->cur));
    if (d) diag_primary(d, p->cur.span, NULL);
}
static void err_eof_close(Parser *p, Span open, const char *close_text) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0205,
                           "没有闭合的括号（缺少 \"%s\"）", close_text);
    if (d) {
        diag_primary(d, p->cur.span, NULL);
        diag_secondary(d, open, "这里开始未闭合");
        diag_help(d, "补上 \"%s\"", close_text);
    }
}
/* 期望一个结束括号；EOF 走 E0205，其它走 E0202 */
static bool expect_close(Parser *p, TokenKind k, Span open, const char *what, const char *close_text) {
    if (p->cur.kind == k) { advance(p); return true; }
    if (at_end(p)) err_eof_close(p, open, close_text);
    else err_expected(p, what);
    return false;
}
static void err_depth(Parser *p) {
    Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0203,
                           "嵌套结构过深（超过 %d 层）", SIU_MAX_DEPTH);
    if (d) {
        diag_primary(d, p->cur.span, NULL);
        diag_help(d, "把表达式拆成多个中间变量，减少括号/块嵌套层数");
    }
}

/* 期望一个标识符；保留字 → E0207 */
static const char *expect_ident(Parser *p, const char *what) {
    if (p->cur.kind == TK_IDENT) {
        const char *name = intern_ident(p, &p->cur);
        advance(p);
        return name;
    }
    if (is_reserved(p->cur.kind)) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0207,
                               "“%s” 是保留字，不能当变量名", token_display(&p->cur));
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "换个名字，例如在后面加 _x");
        }
    } else {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0202,
                               "期望 %s，却遇到 \"%s\"", what, token_display(&p->cur));
        if (d) diag_primary(d, p->cur.span, NULL);
    }
    advance(p);
    return "";
}

/* ---------- 前向声明 ---------- */
static Node *parse_stmt(Parser *p);
static Node *parse_expr(Parser *p);
static Node *parse_block(Parser *p);

/* ---------- 表达式 ---------- */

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
/* 优先级（docs/02 §3.6，低→高）：and → | → ^ → & → not。
 * 二元全部左结合；每层右操作数落到下一层。 */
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
/* 移位 << >>：紧于比较、松于 + - ..（docs/02 §3.6）；左结合。 */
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
            expect_close(p, TK_RPAREN, start, "闭括号 )", ")");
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
            expect_close(p, TK_RBRACKET, start, "闭括号 ]", "]");
            Node *n = ast_new(p->ar, N_INDEX, start);
            if (n) {
                n->a = e; n->b = idx;
                n->span = merge_span(start, p->prev.span);
            }
            e = n ? n : e;
        } else if (p->cur.kind == TK_DOT) {
            Span start = e->span;
            advance(p);
            const char *name = expect_ident(p, "字段名");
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
            skip_newlines(p); /* 括号内换行合法（§2.6 规则3）：表达式后可换行再写 ) */
            expect_close(p, TK_RPAREN, start, "闭括号 )", ")");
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
                                   "这里不应该出现 \"%s\"", token_display(&t));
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
    skip_newlines(p); /* 括号内换行合法（§2.6 规则3）：最后一项后可换行再写 ] */
    expect_close(p, TK_RBRACKET, start, "闭括号 ]", "]");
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

    /* 非 map 形态的 { 在表达式位置 → E0211 裸块 */
    if (p->cur.kind != TK_IDENT && p->cur.kind != TK_STR) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0211,
                               "代码块 \"{}\" 不是表达式");
        if (d) {
            diag_primary(d, start, NULL);
            diag_help(d, "用 fn () { ... } 定义函数值");
        }
        /* 粗恢复：跳过到匹配 } */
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
            Span ksp = p->cur.span;   /* 键 span 必须指向字符串本身，而非 '{' */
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
                                   "map 的键必须是字符串或标识符");
            if (d) {
                diag_primary(d, p->cur.span, NULL);
                diag_help(d, "写成 \"键\": 值 或 键: 值");
            }
            advance(p);
            key = ast_new(p->ar, N_LITERAL, start);
        }
        nl_push(p, &kv, key);

        if (p->cur.kind != TK_COLON) err_expected(p, "冒号 :");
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
    skip_newlines(p); /* 括号内换行合法（§2.6 规则3）：最后一项后可换行再写 } */
    expect_close(p, TK_RBRACE, start, "闭括号 }", "}");
    p->depth--;
    int n = 0;
    Node **arr = nl_finish(p, &kv, &n);
    Node *mp = ast_new(p->ar, N_MAP_LIT, start);
    if (mp) { mp->items = arr; mp->nitems = n; mp->span = merge_span(start, p->prev.span); }
    return mp ? mp : ast_new(p->ar, N_LITERAL, start);
}

/* 函数参数列表，遇到 ) 结束；返回参数节点数写入 outn */
static Node **parse_params(Parser *p, int *outn) {
    NL ps = {0};
    skip_newlines(p);
    if (p->cur.kind == TK_RPAREN) { *outn = 0; return ast_items_new(p->ar, 0); }
    for (;;) {
        const char *name = expect_ident(p, "参数名");
        Span ksp = p->prev.span;
        for (int i = 0; i < ps.n; i++) {
            if (ps.p[i]->name && strcmp(ps.p[i]->name, name) == 0) {
                Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0206,
                                       "参数 \"%s\" 重复", name);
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
    if (p->cur.kind != TK_LPAREN) { err_expected(p, "参数列表 ("); }
    else advance(p);
    int nparams = 0;
    Node **params = parse_params(p, &nparams);
    expect_close(p, TK_RPAREN, start, "闭括号 )", ")");
    skip_newlines(p); /* 函数体允许换行再写 { */
    Node *body = parse_block(p);
    Node *n = ast_new(p->ar, N_FN_EXPR, start);
    if (n) {
        n->items = params; n->nitems = nparams; n->b = body;
        n->span = merge_span(start, p->prev.span);
    }
    return n ? n : ast_new(p->ar, N_LITERAL, start);
}

/* ---------- 语句 ---------- */

static Node *parse_let(Parser *p, bool exported) {
    Span start = p->cur.span;
    advance(p); /* let */
    const char *name = expect_ident(p, "变量名");
    if (p->cur.kind != TK_ASSIGN) err_expected(p, "赋值号 =");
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
                               "fn 后面缺少函数名");
        if (d) {
            diag_primary(d, start, NULL);
            diag_help(d, "匿名函数请写成 let f = fn (参数) { ... }");
        }
        /* 粗恢复：吞掉参数表与函数体 */
        advance(p); /* ( */
        int dummy = 0;
        (void)parse_params(p, &dummy);
        expect_close(p, TK_RPAREN, start, ")", ")");
        (void)parse_block(p);
        return ast_new(p->ar, N_LITERAL, start);
    }
    const char *name = expect_ident(p, "函数名");
    if (p->cur.kind != TK_LPAREN) err_expected(p, "参数列表 (");
    else advance(p);
    int nparams = 0;
    Node **params = parse_params(p, &nparams);
    expect_close(p, TK_RPAREN, start, "闭括号 )", ")");
    skip_newlines(p); /* docs/02 §2.6：函数体是语句的一部分，允许换行再写 { */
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
    skip_newlines(p); /* docs/02 §2.6：else 不能作为新语句开头，换行后仍绑定本 if */
    if (p->cur.kind == TK_ELSE) {
        advance(p);
        skip_newlines(p);
        if (p->cur.kind == TK_IF) {
            n->c = parse_if(p);
        } else if (p->cur.kind == TK_LBRACE) {
            n->c = parse_block(p);
        } else if (!at_end(p)) {
            err_expected(p, "else 后的 if 或代码块");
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
    const char *name = expect_ident(p, "循环变量名");
    if (p->cur.kind != TK_IN) {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0208,
                               "for 循环缺少 \"in\"");
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "写成 for 变量 in 可迭代值 { ... }");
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
    /* docs/02 §2.6：换行在语句边界终止语句。"return" 不在续行例外清单
     * （二元运算符/逗号/=/(/[/{）里，所以 return 后的换行 = 空 return；
     * 不 skip_newlines，否则会把下一行误当成返回值（如 return\n42）。 */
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
            name = expect_ident(p, "别名");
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
            name = expect_ident(p, "别名");
        }
    } else {
        Diagnostic *d = dl_add(p->diags, SEV_ERROR, PH_PARSE, SIU_E0213,
                               "import 后面只能是字符串路径或内置模块名");
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "例如 import \"lib/util.siu\" 或 import math");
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
        /* 保持空 inner：resolver 报 E0308（export 缺少目标） */
    } else {
        /* 不发 E0202：照常解析后续语句/表达式并包成 N_EXPORT，
         * 让 resolver 在 N_EXPORT 分支报 E0308（export 只能用于 fn/let）。 */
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
                                   "不能给这个表达式赋值");
            if (d) {
                diag_primary(d, e->span, NULL);
                diag_help(d, "只能给变量、索引或字段赋值");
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
        err_expected(p, "代码块 {");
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
        /* 错误/语句后同步到语句边界；遇到下一条语句开头即停，勿吞 */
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
                               "语句不能以 \"%s\" 开头", token_display(&p->cur));
        if (d) {
            diag_primary(d, p->cur.span, NULL);
            diag_help(d, "把 \"%s\" 移到上一行行尾，或合并成一条语句", token_display(&p->cur));
        }
        advance(p);
        return NULL;
    }
    if (p->cur.kind == TK_ERROR) { advance(p); return NULL; }
    return parse_expr_or_assign(p);
}

/* ---------- 入口 ---------- */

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
