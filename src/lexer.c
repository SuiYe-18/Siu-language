/* Lexical analysis (docs/02 section 2, docs/03 section 3.1).
 * Lexical errors do not abort the scan: after recording a diagnostic, a
 * TK_ERROR token is produced and scanning continues with the next token.
 */
#include "lexer.h"
#include "common.h"
#include "errors.h"
#include "utf8.h"
#include "strbuf.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

struct Lexer {
    const char *file;
    const char *src;
    size_t      len;
    size_t      pos;
    int         line;      /* 1-based */
    int         col;       /* 1-based; column counted in code points */
    DiagList   *diags;
    SourceSet  *sources;
};

/* ---------- Helpers ---------- */

static inline char lx_peek(Lexer *lx) {
    if (lx->pos >= lx->len) return '\0';
    return lx->src[lx->pos];
}
static inline char lx_peek_at(Lexer *lx, int off) {
    size_t p = lx->pos + (size_t)off;
    if (p >= lx->len) return '\0';
    return lx->src[p];
}

/* Consume one byte and maintain line/column. Callers must guarantee c is a
 * single-byte ASCII character. */
static inline void lx_adv(Lexer *lx) {
    char c = lx->src[lx->pos];
    lx->pos++;
    if (c == '\n') { lx->line++; lx->col = 1; }
    else           { lx->col++; }
}

/* Advance by one UTF-8 code point (used inside comments): a multibyte code
 * point occupies one column (docs/07 section 5), and \n still increments the
 * line number. Comment text produces no token, but the line/column of the
 * token after the comment must be correct. */
static void lx_adv_cp(Lexer *lx) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c < 0x80) { lx_adv(lx); return; }
    uint32_t cp = 0;
    size_t next = lx->pos;
    if (utf8_decode_at(lx->src, lx->len, lx->pos, &cp, &next) && next > lx->pos) {
        lx->pos = next;
        lx->col++;
    } else {
        lx->pos++;
        lx->col++;
    }
}

static inline bool is_digit(char c)      { return c >= '0' && c <= '9'; }
static inline bool is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static inline bool is_alnum(char c) {
    return is_digit(c) || is_alpha(c);
}
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Token mk_tok(Lexer *lx, TokenKind k, int sl, int sc) {
    Token t;
    t.kind = k;
    t.span = span_make(lx->file, sl, sc, lx->line, lx->col);
    t.text = NULL;
    t.value = v_nil();
    return t;
}

/* ---------- Keyword table ---------- */
typedef struct { const char *w; size_t n; TokenKind k; } Kw;
static const Kw KW_TABLE[] = {
    {"let",        3, TK_LET},
    {"fn",         2, TK_FN},
    {"if",         2, TK_IF},
    {"else",       4, TK_ELSE},
    {"while",      5, TK_WHILE},
    {"for",        3, TK_FOR},
    {"in",         2, TK_IN},
    {"return",     6, TK_RETURN},
    {"break",      5, TK_BREAK},
    {"continue",   8, TK_CONTINUE},
    {"import",     6, TK_IMPORT},
    {"export",     6, TK_EXPORT},
    {"as",         2, TK_AS},
    {"true",       4, TK_TRUE},
    {"false",      5, TK_FALSE},
    {"nil",        3, TK_NIL},
    {"and",        3, TK_AND},
    {"or",         2, TK_OR},
    {"not",        3, TK_NOT},
};

/* ---------- Comments ---------- */
static void skip_line_comment(Lexer *lx) {
    while (lx->pos < lx->len && lx_peek(lx) != '\n') {
        lx_adv_cp(lx);
    }
}
static void skip_block_comment(Lexer *lx) {
    int sl = lx->line, sc = lx->col;
    lx_adv(lx); /* / */
    lx_adv(lx); /* * */
    while (lx->pos < lx->len) {
        if (lx_peek(lx) == '*' && lx_peek_at(lx, 1) == '/') {
            lx_adv(lx);
            lx_adv(lx);
            return;
        }
        lx_adv_cp(lx);
    }
    Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0105,
                           "Unclosed block comment (missing \"*/\")");
    if (d) {
        Span sp = span_make(lx->file, sl, sc, sl, sc + 2);
        diag_primary(d, sp, NULL);
        diag_note(d, "Block comment starts at line %d, column %d", sl, sc);
        diag_help(d, "Add \"*/\" at the end of the comment");
    }
}

/* ---------- Identifiers ---------- */
static Token lex_ident(Lexer *lx) {
    int sl = lx->line, sc = lx->col;
    size_t start = lx->pos;
    while (is_alnum(lx_peek(lx))) lx_adv(lx);
    size_t len = lx->pos - start;
    const char *text = lx->src + start;

    TokenKind kind = TK_IDENT;
    for (size_t i = 0; i < sizeof(KW_TABLE)/sizeof(KW_TABLE[0]); i++) {
        if (KW_TABLE[i].n == len && memcmp(KW_TABLE[i].w, text, len) == 0) {
            kind = KW_TABLE[i].k;
            break;
        }
    }

    Token t = mk_tok(lx, kind, sl, sc);
    t.text = (kind == TK_IDENT) ? text : token_kind_text(kind);

    if (kind == TK_IDENT && len > 255) {
        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0107,
                               "Identifier too long (%zu characters, limit 255)", len);
        if (d) {
            diag_primary(d, t.span, NULL);
            diag_help(d, "Shorten the variable or function name");
        }
        t.kind = TK_ERROR;
    }
    return t;
}

/* ---------- Numbers ---------- */
static Token lex_number(Lexer *lx, char first) {
    int sl = lx->line, sc = lx->col;
    size_t start = lx->pos;
    char buf[128];
    size_t blen = 0;
    #define NPUT(c) do { if (blen < sizeof(buf) - 1) buf[blen++] = (char)(c); } while (0)

    int base = 10;
    bool bad = false;

    NPUT(first);
    lx_adv(lx);

    bool had_prefix = false;
    if (first == '0' && (lx_peek(lx) == 'x' || lx_peek(lx) == 'X')) {
        base = 16;
        NPUT(lx_peek(lx)); lx_adv(lx);
        had_prefix = true;
    } else if (first == '0' && (lx_peek(lx) == 'b' || lx_peek(lx) == 'B')) {
        base = 2;
        NPUT(lx_peek(lx)); lx_adv(lx);
        had_prefix = true;
    }

    /* Without a prefix, the first character itself is a valid digit; with a 0x/0b prefix, more digits are still required */
    bool any_digit = !had_prefix;
    for (;;) {
        char c = lx_peek(lx);
        int dv = (base == 16) ? hexval(c) : ((base == 2) ? ((c=='0'||c=='1') ? (c-'0') : -1)
                                                         : (is_digit(c) ? (c-'0') : -1));
        if (dv >= 0) { NPUT(c); any_digit = true; lx_adv(lx); continue; }
        if (c == '_') {
            lx_adv(lx);
            char n = lx_peek(lx);
            int ndv = (base == 16) ? hexval(n) : ((base == 2) ? ((n=='0'||n=='1') ? 0 : -1)
                                                             : (is_digit(n) ? 0 : -1));
            if (ndv < 0) bad = true;
            continue;
        }
        break;
    }
    if (!any_digit) bad = true;

    bool is_float = false;
    if (base == 10 && lx_peek(lx) == '.') {
        if (lx_peek_at(lx, 1) == '.') {
            /* .. operator; not consumed as part of a number */
        } else if (is_digit(lx_peek_at(lx, 1))) {
            is_float = true;
            NPUT('.'); lx_adv(lx);
            while (is_digit(lx_peek(lx))) { NPUT(lx_peek(lx)); lx_adv(lx); }
        } else {
            bad = true;
            NPUT('.'); lx_adv(lx);
        }
    }

    if (base == 10 && (lx_peek(lx) == 'e' || lx_peek(lx) == 'E')) {
        size_t save_pos = lx->pos; int save_line = lx->line, save_col = lx->col;
        size_t save_blen = blen;
        NPUT('e'); lx_adv(lx);
        if (lx_peek(lx) == '+' || lx_peek(lx) == '-') { NPUT(lx_peek(lx)); lx_adv(lx); }
        if (is_digit(lx_peek(lx))) {
            is_float = true;
            while (is_digit(lx_peek(lx))) { NPUT(lx_peek(lx)); lx_adv(lx); }
        } else {
            lx->pos = save_pos; lx->line = save_line; lx->col = save_col; blen = save_blen;
        }
    }

    if (is_alpha(lx_peek(lx))) {
        bad = true;
        while (is_alnum(lx_peek(lx))) { NPUT(lx_peek(lx)); lx_adv(lx); }
    }
    buf[blen] = '\0';

    Token t = mk_tok(lx, TK_ERROR, sl, sc);
    t.text = lx->src + start;

    if (bad) {
        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0104,
                               "Invalid numeric literal \"%.*s\",",
                               (int)(lx->pos - start), lx->src + start);
        if (d) {
            diag_primary(d, t.span, NULL);
            if (lx->src[start] == '.' ) {
                diag_help(d, "Write it in the form 0.5");
            } else if (blen > 0 && buf[blen-1] == '.') {
                diag_help(d, "The fractional part needs a digit, for example 1.0");
            } else {
                diag_help(d, "A number and an identifier must be separated by a space or operator");
            }
        }
        return t;
    }

    if (is_float) {
        t.kind = TK_FLOAT;
        t.value = v_float(strtod(buf, NULL));
        return t;
    }

    /* Integer parsing with overflow checks */
    int64_t v = 0;
    bool overflow = false;
    const char *p = buf;
    if (base == 16) {
        p += 2;
        while (*p) {
            int dv = hexval(*p);
            if (v > (INT64_MAX - dv) / 16) { overflow = true; break; }
            v = v * 16 + dv; p++;
        }
    } else if (base == 2) {
        p += 2;
        while (*p) {
            int dv = *p - '0';
            if (v > (INT64_MAX - dv) / 2) { overflow = true; break; }
            v = v * 2 + dv; p++;
        }
    } else {
        while (*p) {
            int dv = *p - '0';
            if (v > (INT64_MAX - dv) / 10) { overflow = true; break; }
            v = v * 10 + dv; p++;
        }
    }
    if (overflow) {
        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0108,
                               "Integer literal \"%s\" exceeds the 64-bit integer range", buf);
        if (d) {
            diag_primary(d, t.span, NULL);
            diag_help(d, "Use a floating-point number or reduce the value");
        }
        return t;
    }
    t.kind = TK_INT;
    t.value = v_int(v);
    return t;
    #undef NPUT
}

/* Leading '.': may be .., .5 (invalid), or field access . */
static Token lex_dot(Lexer *lx) {
    int sl = lx->line, sc = lx->col;
    if (lx_peek_at(lx, 1) == '.') {
        lx_adv(lx); lx_adv(lx);
        Token t = mk_tok(lx, TK_DOTDOT, sl, sc);
        t.text = "..";
        return t;
    }
    if (is_digit(lx_peek_at(lx, 1))) {
        size_t start = lx->pos;
        lx_adv(lx); /* . */
        while (is_digit(lx_peek(lx))) lx_adv(lx);
        Token t = mk_tok(lx, TK_ERROR, sl, sc);
        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0104,
                               "Invalid numeric literal \"%.*s\",",
                               (int)(lx->pos - start), lx->src + start);
        if (d) {
            diag_primary(d, t.span, NULL);
            diag_help(d, "The integer part needs a digit, for example 0.5");
        }
        return t;
    }
    lx_adv(lx);
    Token t = mk_tok(lx, TK_DOT, sl, sc);
    t.text = ".";
    return t;
}

/* ---------- Strings ---------- */
static Token lex_string(Lexer *lx, char quote) {
    int sl = lx->line, sc = lx->col;
    Span open_sp = span_make(lx->file, sl, sc, sl, sc + 1);
    lx_adv(lx); /* opening quote */

    StrBuf sb; sb_init(&sb);
    bool closed = false;
    bool had_err = false;

    while (lx->pos < lx->len) {
        char c = lx_peek(lx);
        if (c == quote) { lx_adv(lx); closed = true; break; }
        /* docs/02 section 2.4: raw newlines are allowed inside strings
         * (multiline strings); \n goes through the ASCII branch below and is
         * appended, with lx_adv incrementing the line number. No longer breaks
         * early at a newline to report an unterminated string. */

        if (c == '\\') {
            lx_adv(lx);
            char e = lx_peek(lx);
            switch (e) {
                case '\\': sb_appendc(&sb, '\\'); lx_adv(lx); break;
                case '"': case '\'': sb_appendc(&sb, e); lx_adv(lx); break;
                case 'n': sb_appendc(&sb, '\n'); lx_adv(lx); break;
                case 'r': sb_appendc(&sb, '\r'); lx_adv(lx); break;
                case 't': sb_appendc(&sb, '\t'); lx_adv(lx); break;
                case '0': sb_appendc(&sb, '\0'); lx_adv(lx); break;
                case 'u': {
                    lx_adv(lx);
                    if (lx_peek(lx) != '{') { had_err = true; break; }
                    lx_adv(lx);
                    uint32_t cp = 0; int nd = 0; bool ok = true;
                    while (lx->pos < lx->len && lx_peek(lx) != '}') {
                        int dv = hexval(lx_peek(lx));
                        if (dv < 0 || nd >= 6) { ok = false; break; }
                        cp = cp * 16 + (uint32_t)dv;
                        lx_adv(lx); nd++;
                    }
                    if (!ok || lx_peek(lx) != '}') {
                        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0103,
                                               "Invalid escape sequence \"\\u\" in string");
                        if (d) diag_help(d, "Write \\u{XXXX}, where X is 1-6 hexadecimal digits");
                        had_err = true;
                        break;
                    }
                    lx_adv(lx); /* } */
                    char tmp[8]; size_t w = utf8_write_cp(tmp, cp);
                    if (w == 0) {
                        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0103,
                                               "Escape \"\\u{...}\" in string is not a valid code point");
                        (void)d;
                        had_err = true;
                        break;
                    }
                    sb_append_len(&sb, tmp, w);
                    break;
                }
                case '\0': had_err = true; break;
                default: {
                    char msg[8];
                    snprintf(msg, sizeof(msg), "\\%c", e);
                    Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0103,
                                           "Invalid escape sequence \"%s\" in string", msg);
                    if (d) diag_help(d, "Valid escapes: \\\\ \\\" \\' \\n \\r \\t \\0 \\u{XXXX}");
                    had_err = true;
                    lx_adv(lx);
                    break;
                }
            }
            continue;
        }

        if ((unsigned char)c < 0x80) {
            sb_appendc(&sb, c);
            lx_adv(lx);
        } else {
            uint32_t cp; size_t next = 0;
            if (utf8_decode_at(lx->src, lx->len, lx->pos, &cp, &next)) {
                sb_append_len(&sb, lx->src + lx->pos, next - lx->pos);
                lx->pos = next; lx->col++;
            } else {
                sb_appendc(&sb, c); lx_adv(lx);
            }
        }
    }

    Token t = mk_tok(lx, TK_ERROR, sl, sc);
    t.text = NULL;

    if (!closed) {
        Diagnostic *d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0102,
                               "String is missing its closing quote");
        if (d) {
            diag_primary(d, open_sp, NULL);
            diag_note(d, "String opened at line %d, column %d is not closed", sl, sc);
            diag_help(d, "Add the closing quote \"%c\"", quote);
        }
        sb_free(&sb);
        return t;
    }
    if (had_err) { sb_free(&sb); return t; }

    size_t n = sb.len;
    char *owned = sb_take(&sb);
    Str *s = str_new(owned ? owned : "", n);
    if (owned) siu_free(owned);
    if (!s) {
        t.kind = TK_ERROR;
        return t;
    }
    t.kind = TK_STR;
    t.value = v_str_owned(s);
    return t;
}

/* ---------- Unrecognized characters ---------- */
static Token lex_unknown(Lexer *lx) {
    int sl = lx->line, sc = lx->col;
    unsigned char b = (unsigned char)lx_peek(lx);
    uint32_t cp = b; size_t next = lx->pos + 1;
    if (b >= 0x80) {
        (void)utf8_decode_at(lx->src, lx->len, lx->pos, &cp, &next);
    }
    Diagnostic *d;
    if (b >= 0x20 && b < 0x7f) {
        d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0101,
                   "Unrecognized character \"%c\" (U+%04X)", (char)b, (unsigned)cp);
    } else {
        d = dl_add(lx->diags, SEV_ERROR, PH_LEX, SIU_E0101,
                   "Unrecognized character (U+%04X)", (unsigned)cp);
    }
    if (d) {
        Span sp = span_make(lx->file, sl, sc, sl, sc + 1);
        diag_primary(d, sp, NULL);
        diag_help(d, "Identifiers may only contain ASCII letters, digits, and underscores");
    }
    lx->pos = next; lx->col++;
    return mk_tok(lx, TK_ERROR, sl, sc);
}

/* ---------- Public interface ---------- */

Lexer *lexer_new(const char *file, const char *src, size_t len,
                 DiagList *diags, SourceSet *sources) {
    Lexer *lx = (Lexer *)siu_calloc(1, sizeof(Lexer));
    if (!lx) return NULL;
    lx->src = src;
    lx->len = len;
    lx->line = 1;
    lx->col = 1;
    lx->diags = diags;
    lx->sources = sources;

    const char *f = ss_add(sources, file, src, len);
    lx->file = f ? f : file;

    if (len > 0) {
        size_t off = utf8_validate((const unsigned char *)src, len);
        if (off != 0) {
            Diagnostic *d = dl_add(diags, SEV_ERROR, PH_LEX, SIU_E0106,
                                   "Source file is not valid UTF-8 (byte %zu)", off + 1);
            if (d) {
                Span sp = span_make(lx->file, 1, 1, 1, 2);
                diag_primary(d, sp, NULL);
                diag_help(d, "Save the source file in UTF-8 encoding");
            }
        }
    }
    if (len >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        lx->pos = 3;
    }
    return lx;
}

void lexer_free(Lexer *lx) {
    if (!lx) return;
    siu_free(lx);
}

Token lexer_next(Lexer *lx) {
    for (;;) {
        char c = lx_peek(lx);
        if (c == ' ' || c == '\t' || c == '\r') { lx_adv(lx); continue; }
        if (c == '\n') {
            int sl = lx->line, sc = lx->col;
            lx_adv(lx);
            return mk_tok(lx, TK_NEWLINE, sl, sc);
        }
        if (c == '/') {
            if (lx_peek_at(lx, 1) == '/')  { lx_adv(lx); lx_adv(lx); skip_line_comment(lx); continue; }
            if (lx_peek_at(lx, 1) == '*')  { skip_block_comment(lx); continue; }
            int sl = lx->line, sc = lx->col;
            lx_adv(lx);
            Token t = mk_tok(lx, TK_SLASH, sl, sc); t.text = "/"; return t;
        }
        if (c == '#') { lx_adv(lx); skip_line_comment(lx); continue; }
        break;
    }

    if (lx->pos >= lx->len) {
        return mk_tok(lx, TK_EOF, lx->line, lx->col);
    }

    char c = lx_peek(lx);
    if (is_digit(c)) return lex_number(lx, c);
    if (c == '.')    return lex_dot(lx);
    if (c == '"' || c == '\'') return lex_string(lx, c);
    if (is_alpha(c)) return lex_ident(lx);

    int sl = lx->line, sc = lx->col;
    switch (c) {
        case '+': lx_adv(lx); { Token t = mk_tok(lx, TK_PLUS, sl, sc);  t.text = "+"; return t; }
        case '-': lx_adv(lx); { Token t = mk_tok(lx, TK_MINUS, sl, sc); t.text = "-"; return t; }
        case '*': lx_adv(lx); { Token t = mk_tok(lx, TK_STAR, sl, sc);  t.text = "*"; return t; }
        case '%': lx_adv(lx); { Token t = mk_tok(lx, TK_PERCENT, sl, sc); t.text = "%"; return t; }
        case ';': lx_adv(lx); { Token t = mk_tok(lx, TK_SEMI, sl, sc);  t.text = ";"; return t; }
        case ',': lx_adv(lx); { Token t = mk_tok(lx, TK_COMMA, sl, sc); t.text = ","; return t; }
        case ':': lx_adv(lx); { Token t = mk_tok(lx, TK_COLON, sl, sc); t.text = ":"; return t; }
        case '(': lx_adv(lx); { Token t = mk_tok(lx, TK_LPAREN, sl, sc); t.text = "("; return t; }
        case ')': lx_adv(lx); { Token t = mk_tok(lx, TK_RPAREN, sl, sc); t.text = ")"; return t; }
        case '[': lx_adv(lx); { Token t = mk_tok(lx, TK_LBRACKET, sl, sc); t.text = "["; return t; }
        case ']': lx_adv(lx); { Token t = mk_tok(lx, TK_RBRACKET, sl, sc); t.text = "]"; return t; }
        case '{': lx_adv(lx); { Token t = mk_tok(lx, TK_LBRACE, sl, sc); t.text = "{"; return t; }
        case '}': lx_adv(lx); { Token t = mk_tok(lx, TK_RBRACE, sl, sc); t.text = "}"; return t; }
        case '=':
            if (lx_peek_at(lx, 1) == '=') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_EQ, sl, sc); t.text = "=="; return t; }
            lx_adv(lx); { Token t = mk_tok(lx, TK_ASSIGN, sl, sc); t.text = "="; return t; }
        case '!':
            if (lx_peek_at(lx, 1) == '=') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_NE, sl, sc); t.text = "!="; return t; }
            lx_adv(lx); { Token t = mk_tok(lx, TK_BANG, sl, sc); t.text = "!"; return t; }
        case '<':
            if (lx_peek_at(lx, 1) == '<') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_SHL, sl, sc); t.text = "<<"; return t; }
            if (lx_peek_at(lx, 1) == '=') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_LE, sl, sc); t.text = "<="; return t; }
            lx_adv(lx); { Token t = mk_tok(lx, TK_LT, sl, sc); t.text = "<"; return t; }
        case '>':
            if (lx_peek_at(lx, 1) == '>') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_SHR, sl, sc); t.text = ">>"; return t; }
            if (lx_peek_at(lx, 1) == '=') { lx_adv(lx); lx_adv(lx); Token t = mk_tok(lx, TK_GE, sl, sc); t.text = ">="; return t; }
            lx_adv(lx); { Token t = mk_tok(lx, TK_GT, sl, sc); t.text = ">"; return t; }
        case '&': lx_adv(lx); { Token t = mk_tok(lx, TK_BITAND, sl, sc); t.text = "&"; return t; }
        case '|': lx_adv(lx); { Token t = mk_tok(lx, TK_BITOR, sl, sc); t.text = "|"; return t; }
        case '^': lx_adv(lx); { Token t = mk_tok(lx, TK_BXOR, sl, sc);  t.text = "^"; return t; }
        case '~': lx_adv(lx); { Token t = mk_tok(lx, TK_BNOT, sl, sc);  t.text = "~"; return t; }
        default:
            return lex_unknown(lx);
    }
}

const char *token_kind_text(TokenKind kind) {
    switch (kind) {
        case TK_EOF:        return "<eof>";
        case TK_ERROR:      return "<error>";
        case TK_NEWLINE:    return "<newline>";
        case TK_IDENT:      return "<ident>";
        case TK_INT:        return "<int>";
        case TK_FLOAT:      return "<float>";
        case TK_STR:        return "<string>";
        case TK_LET:        return "let";
        case TK_FN:         return "fn";
        case TK_IF:         return "if";
        case TK_ELSE:       return "else";
        case TK_WHILE:      return "while";
        case TK_FOR:        return "for";
        case TK_IN:         return "in";
        case TK_RETURN:     return "return";
        case TK_BREAK:      return "break";
        case TK_CONTINUE:   return "continue";
        case TK_IMPORT:     return "import";
        case TK_EXPORT:     return "export";
        case TK_AS:         return "as";
        case TK_TRUE:       return "true";
        case TK_FALSE:      return "false";
        case TK_NIL:        return "nil";
        case TK_AND:        return "and";
        case TK_OR:         return "or";
        case TK_NOT:        return "not";
        case TK_PLUS:       return "+";
        case TK_MINUS:      return "-";
        case TK_STAR:       return "*";
        case TK_SLASH:      return "/";
        case TK_PERCENT:    return "%";
        case TK_DOTDOT:     return "..";
        case TK_EQ:         return "==";
        case TK_NE:         return "!=";
        case TK_LT:         return "<";
        case TK_LE:         return "<=";
        case TK_GT:         return ">";
        case TK_GE:         return ">=";
        case TK_ASSIGN:     return "=";
        case TK_BANG:       return "!";
        case TK_LPAREN:     return "(";
        case TK_RPAREN:     return ")";
        case TK_LBRACKET:   return "[";
        case TK_RBRACKET:   return "]";
        case TK_LBRACE:     return "{";
        case TK_RBRACE:     return "}";
        case TK_COMMA:      return ",";
        case TK_SEMI:       return ";";
        case TK_COLON:      return ":";
        case TK_DOT:        return ".";
        case TK_BITAND:     return "&";
        case TK_BITOR:      return "|";
        case TK_BXOR:       return "^";
        case TK_BNOT:       return "~";
        case TK_SHL:        return "<<";
        case TK_SHR:        return ">>";
    }
    return "?";
}

const char *token_display(const Token *t) {
    static char buf[128];
    switch (t->kind) {
        case TK_IDENT:
        case TK_INT:
        case TK_FLOAT:
            return t->text ? t->text : token_kind_text(t->kind);
        case TK_STR:
            if (t->value.type == V_STR && t->value.as.s) {
                snprintf(buf, sizeof(buf), "\"%s\"", t->value.as.s->data);
                return buf;
            }
            return "\"...\"";
        default:
            return token_kind_text(t->kind);
    }
}
