/* `siu tokens <file.siu> [--json]` (docs/08 sec 3).
 *
 * Responsibility boundaries (docs/08 sec 4):
 *   - This file performs no semantic checking; it only drives the lexer and prints per contract;
 *   - Lexical errors are recorded in DiagList by the lexer; this file only renders them to stderr;
 *   - The raw token text is sliced from the source buffer by (line,col) -> byte offset, not relying on Token.text
 *     (because STR/NEWLINE/EOF/keyword/punctuation text does not all point into the source buffer).
 */
#include "siu/tokens.h"
#include "siu/platform.h"

#include "lexer.h"
#include "diag.h"
#include "errors.h"
#include "common.h"
#include "utf8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#define TOK_EXIT_OK     0
#define TOK_EXIT_USAGE  64
#define TOK_EXIT_LEX    65
#define TOK_EXIT_INPUT  66
#define TOK_EXIT_IO     74

/* docs/08 sec 3.1: source size limit 64 MiB (exceeded -> E0602) */
#define TOK_MAX_SOURCE  (64u * 1024u * 1024u)

/* ------------------------------------------------------------------ */
/* docs/08 sec 1.10: public kind strings (one-to-one with TokenKind in src/lexer.h) */
/* ------------------------------------------------------------------ */
const char *siu_token_kind_name(int kind) {
    switch ((TokenKind)kind) {
        case TK_EOF:       return "EOF";
        case TK_ERROR:     return "ERROR";
        case TK_NEWLINE:   return "NEWLINE";
        case TK_IDENT:     return "IDENT";
        case TK_INT:       return "INT";
        case TK_FLOAT:     return "FLOAT";
        case TK_STR:       return "STR";
        case TK_LET:       return "KW_LET";
        case TK_FN:        return "KW_FN";
        case TK_IF:        return "KW_IF";
        case TK_ELSE:      return "KW_ELSE";
        case TK_WHILE:     return "KW_WHILE";
        case TK_FOR:       return "KW_FOR";
        case TK_IN:        return "KW_IN";
        case TK_RETURN:    return "KW_RETURN";
        case TK_BREAK:     return "KW_BREAK";
        case TK_CONTINUE:  return "KW_CONTINUE";
        case TK_IMPORT:    return "KW_IMPORT";
        case TK_EXPORT:    return "KW_EXPORT";
        case TK_AS:        return "KW_AS";
        case TK_TRUE:      return "LIT_TRUE";
        case TK_FALSE:     return "LIT_FALSE";
        case TK_NIL:       return "LIT_NIL";
        case TK_AND:       return "OP_AND";
        case TK_OR:        return "OP_OR";
        case TK_NOT:       return "OP_NOT";
        case TK_PLUS:      return "OP_PLUS";
        case TK_MINUS:     return "OP_MINUS";
        case TK_STAR:      return "OP_STAR";
        case TK_SLASH:     return "OP_SLASH";
        case TK_PERCENT:   return "OP_PERCENT";
        case TK_DOTDOT:    return "OP_DOTDOT";
        case TK_EQ:        return "OP_EQ";
        case TK_NE:        return "OP_NE";
        case TK_LT:        return "OP_LT";
        case TK_LE:        return "OP_LE";
        case TK_GT:        return "OP_GT";
        case TK_GE:        return "OP_GE";
        case TK_ASSIGN:    return "OP_ASSIGN";
        case TK_BANG:      return "OP_BANG";
        case TK_LPAREN:    return "PUNC_LPAREN";
        case TK_RPAREN:    return "PUNC_RPAREN";
        case TK_LBRACKET:  return "PUNC_LBRACKET";
        case TK_RBRACKET:  return "PUNC_RBRACKET";
        case TK_LBRACE:    return "PUNC_LBRACE";
        case TK_RBRACE:    return "PUNC_RBRACE";
        case TK_COMMA:     return "PUNC_COMMA";
        case TK_SEMI:      return "PUNC_SEMI";
        case TK_COLON:     return "PUNC_COLON";
        case TK_DOT:       return "PUNC_DOT";
        case TK_BITAND:    return "BITAND";
        case TK_BITOR:     return "BITOR";
        case TK_BXOR:      return "BXOR";
        case TK_BNOT:      return "BNOT";
        case TK_SHL:       return "SHL";
        case TK_SHR:       return "SHR";
    }
    return "ERROR";
}

/* ------------------------------------------------------------------ */
/* JSON string escaping: write a raw byte range as a JSON string literal (with both quotes).
 * Valid UTF-8 multi-byte sequences are passed through verbatim; control characters <0x20 become \uXXXX or a short escape. */
/* ------------------------------------------------------------------ */
static void json_emit_str(const char *s, size_t n) {
    putchar('"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\n': fputs("\\n", stdout);  break;
            case '\t': fputs("\\t", stdout);  break;
            case '\r': fputs("\\r", stdout);  break;
            case '\b': fputs("\\b", stdout);  break;
            case '\f': fputs("\\f", stdout);  break;
            default:
                if (c < 0x20) {
                    printf("\\u%04X", (unsigned)c);
                } else {
                    putchar(c);
                }
        }
    }
    putchar('"');
}

/* ------------------------------------------------------------------ */
/* Cursor mapping (line,col) -> byte offset.
 * Lexical tokens are emitted in source order, so the cursor moves monotonically forward; no rescan from the start per token.
 * Columns are counted by code point (docs/07 sec 5): one UTF-8 code point = 1 column; a Tab is also 1 column
 * (Tab expansion to 4 spaces only happens when diag.c renders the caret, and does not change the column field). */
/* ------------------------------------------------------------------ */
typedef struct {
    const char *src;
    size_t      len;
    size_t      base;     /* start byte after the BOM; offset is zeroed here */
    size_t      byte;
    int         line;
    int         col;
} PosCursor;

static void pos_cursor_init(PosCursor *pc, const char *src, size_t len) {
    pc->src = src;
    pc->len = len;
    pc->base = 0;
    if (len >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        pc->base = 3;
    }
    pc->byte = pc->base;
    pc->line = 1;
    pc->col = 1;
}

/* Advance the cursor until it lands exactly on (target_line, target_col); return the offset of that position (relative to after the BOM). */
static long long pos_advance_to(PosCursor *pc, int target_line, int target_col) {
    while (pc->line < target_line ||
           (pc->line == target_line && pc->col < target_col)) {
        if (pc->byte >= pc->len) break;
        uint32_t cp = 0;
        size_t next = pc->byte;
        if (!utf8_decode_at(pc->src, pc->len, pc->byte, &cp, &next) || next <= pc->byte) {
            next = pc->byte + 1; /* invalid byte: advance 1 byte to avoid stalling */
        }
        if (cp == '\n') { pc->line++; pc->col = 1; }
        else            { pc->col++; }
        pc->byte = next;
    }
    return (long long)(pc->byte - pc->base);
}

/* ------------------------------------------------------------------ */
/* Small diagnostic rendering helper (used when the file cannot be opened or the size limit is exceeded) */
/* ------------------------------------------------------------------ */
static int emit_io_error(DiagList *dl, const char *code, const char *msg,
                         SourceSet *sources, int json_mode, int exit_code) {
    Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, code, "%s", msg);
    (void)d;
    RenderOpts ro;
    memset(&ro, 0, sizeof ro);
    ro.color = false;
    ro.json = json_mode != 0;
    ro.no_warn = false;
    ro.trace = false;
    ro.max_errors = 20;
    ro.source_root = NULL;
    ro.sources = sources;
    (void)diag_render_all(dl, &ro, stderr);
    return exit_code;
}

/* ------------------------------------------------------------------ */
/* Main entry point */
/* ------------------------------------------------------------------ */
int siu_cmd_tokens(const char *file, int json_mode, SourceSet *sources) {
    DiagList diags;
    dl_init(&diags);

    if (file == NULL || file[0] == '\0') {
        int rc = emit_io_error(&diags, SIU_E0702,
                               "tokens: missing argument \"source file\"", sources, json_mode,
                               TOK_EXIT_USAGE);
        dl_free(&diags);
        return rc;
    }

    /* --- File reachability / size (docs/08 sec 3.1) --- */
    bool is_dir = false;
    (void)plat_is_dir(file, &is_dir);

    int64_t fsize = 0;
    if (is_dir || plat_stat_size(file, &fsize) != 0) {
        char msg[1204];
        snprintf(msg, sizeof msg, "cannot read input file: %s", file);
        int rc = emit_io_error(&diags, SIU_E0601, msg, sources, json_mode,
                               TOK_EXIT_INPUT);
        dl_free(&diags);
        return rc;
    }
    if (fsize < 0 || (uint64_t)fsize > TOK_MAX_SOURCE) {
        char msg[160];
        snprintf(msg, sizeof msg, "source file exceeds the 64 MiB limit (%" PRId64 " bytes)",
                 fsize);
        int rc = emit_io_error(&diags, SIU_E0602, msg, sources, json_mode,
                               TOK_EXIT_IO);
        dl_free(&diags);
        return rc;
    }

    char *src = NULL;
    size_t srclen = 0;
    if (plat_read_all(file, &src, &srclen) != 0) {
        char ebuf[256];
        char msg[1204];
        plat_last_error_utf8(ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "failed to read \"%s\": %s", file, ebuf);
        int rc = emit_io_error(&diags, SIU_E0602, msg, sources, json_mode,
                               TOK_EXIT_IO);
        dl_free(&diags);
        return rc;
    }

    /* --- Lexical scan --- */
    Lexer *lx = lexer_new(file, src, srclen, &diags, sources);
    if (lx == NULL) {
        int rc = emit_io_error(&diags, SIU_E9000, "out of memory: cannot create lexer",
                               sources, json_mode, TOK_EXIT_IO);
        siu_free(src);
        dl_free(&diags);
        return rc;
    }

    PosCursor pc;
    pos_cursor_init(&pc, src, srclen);

    for (;;) {
        Token t = lexer_next(lx);

        long long start_off = pos_advance_to(&pc, t.span.line, t.span.col);
        long long end_off   = pos_advance_to(&pc, t.span.end_line, t.span.end_col);
        if (end_off < start_off) end_off = start_off;

        size_t text_n = (size_t)(end_off - start_off);
        const char *text_ptr = src + pc.base + start_off;
        if (pc.base + (size_t)end_off > srclen) {
            text_ptr = src + srclen;
            text_n = 0;
        }

        const char *kn = siu_token_kind_name((int)t.kind);

        if (json_mode) {
            /* docs/08 sec 3.2: fixed field order kind,text,line,column,end_line,end_column,offset */
            printf("{\"kind\":\"%s\",\"text\":", kn);
            json_emit_str(text_ptr, text_n);
            printf(",\"line\":%d,\"column\":%d,\"end_line\":%d,\"end_column\":%d,\"offset\":%lld}\n",
                   t.span.line, t.span.col,
                   t.span.end_line, t.span.end_col, start_off);
        } else {
            /* docs/08 sec 3.3: human-readable table (column-width alignment is display-only) */
            printf("%-14s ", kn);
            json_emit_str(text_ptr, text_n);
            printf("  @ %d:%d-%d:%d  (off=%lld)\n",
                   t.span.line, t.span.col,
                   t.span.end_line, t.span.end_col, start_off);
        }

        if (t.kind == TK_EOF) break;
    }

    lexer_free(lx);

    /* --- Render lexical diagnostics to stderr (same DiagList rendering as other subcommands) --- */
    RenderOpts ro;
    memset(&ro, 0, sizeof ro);
    ro.color = false;
    ro.json = json_mode != 0;
    ro.no_warn = false;
    ro.trace = false;
    ro.max_errors = 20;
    ro.source_root = NULL;
    ro.sources = sources;
    int nerr = dl_error_count(&diags);
    (void)diag_render_all(&diags, &ro, stderr);

    siu_free(src);
    dl_free(&diags);
    return nerr > 0 ? TOK_EXIT_LEX : TOK_EXIT_OK;
}
