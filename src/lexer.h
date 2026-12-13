/* Siu lexical analysis (docs/02 sec 2)
 * Tokens carry a Span, used by diagnostics and the instruction-level Span table.
 */
#ifndef SIU_LEXER_H
#define SIU_LEXER_H

#include <stddef.h>
#include "diag.h"
#include "value.h"

typedef enum TokenKind {
    TK_EOF = 0,
    TK_ERROR,        /* lexical error already recorded in DiagList, but the Token is still emitted for parser sync recovery */
    TK_NEWLINE,

    TK_IDENT,
    TK_INT,
    TK_FLOAT,
    TK_STR,

    /* 13 keywords */
    TK_LET,
    TK_FN,
    TK_IF,
    TK_ELSE,
    TK_WHILE,
    TK_FOR,
    TK_IN,
    TK_RETURN,
    TK_BREAK,
    TK_CONTINUE,
    TK_IMPORT,
    TK_EXPORT,
    TK_AS,

    /* reserved literals and logical operators */
    TK_TRUE,
    TK_FALSE,
    TK_NIL,
    TK_AND,
    TK_OR,
    TK_NOT,

    /* operators and punctuation */
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_PERCENT,
    TK_DOTDOT,
    TK_EQ,
    TK_NE,
    TK_LT,
    TK_LE,
    TK_GT,
    TK_GE,
    TK_ASSIGN,
    TK_BANG,          /* ! equivalent to not */
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACKET,
    TK_RBRACKET,
    TK_LBRACE,
    TK_RBRACE,
    TK_COMMA,
    TK_SEMI,
    TK_COLON,
    TK_DOT,

    /* Bitwise operators (docs/02 sec 3.6, docs/08 sec 1.7): operator punctuation, not keywords.
     * Appended at the end of the enum so existing kind numeric values stay unchanged (50 -> 56). */
    TK_BITAND,        /* &  */
    TK_BITOR,         /* |  */
    TK_BXOR,          /* ^  */
    TK_BNOT,          /* ~ (unary) */
    TK_SHL,           /* << */
    TK_SHR            /* >> */
} TokenKind;

typedef struct Token {
    TokenKind   kind;
    Span        span;
    const char *text;    /* raw text of identifier/number/punctuation (interned); NULL otherwise */
    Value       value;   /* literal value for TK_INT / TK_FLOAT / TK_STR */
} Token;

/* Display text for keywords/punctuation, e.g. TK_LET -> "let", TK_RBRACE -> "}" */
const char *token_kind_text(TokenKind kind);
/* Token display used in error messages: identifier/number/string show raw text (strings quoted), keyword shows the keyword itself */
const char *token_display(const Token *t);

typedef struct Lexer Lexer;

/* file is interned by ss_add; ownership of src does not transfer (lexer only reads) */
Lexer *lexer_new(const char *file, const char *src, size_t len,
                 DiagList *diags, SourceSet *sources);
void   lexer_free(Lexer *lx);
Token  lexer_next(Lexer *lx);

#endif /* SIU_LEXER_H */
