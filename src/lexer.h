/* Siu 词法分析（docs/02 §2）
 * Token 带 Span，供诊断与指令级 Span 表使用。
 */
#ifndef SIU_LEXER_H
#define SIU_LEXER_H

#include <stddef.h>
#include "diag.h"
#include "value.h"

typedef enum TokenKind {
    TK_EOF = 0,
    TK_ERROR,        /* 词法错误已记入 DiagList，但 Token 仍然产出，供解析器同步恢复 */
    TK_NEWLINE,

    TK_IDENT,
    TK_INT,
    TK_FLOAT,
    TK_STR,

    /* 13 关键字 */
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

    /* 保留字面量与逻辑词 */
    TK_TRUE,
    TK_FALSE,
    TK_NIL,
    TK_AND,
    TK_OR,
    TK_NOT,

    /* 运算符与标点 */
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
    TK_BANG,          /* ! 等价 not */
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

    /* 位运算符（docs/02 §3.6，docs/08 §1.7）：运算符标点，不是关键字。
     * 追加在枚举末尾，保持既有 kind 数值不变（50 → 56）。 */
    TK_BITAND,        /* &  */
    TK_BITOR,         /* |  */
    TK_BXOR,          /* ^  */
    TK_BNOT,          /* ~ （一元） */
    TK_SHL,           /* << */
    TK_SHR            /* >> */
} TokenKind;

typedef struct Token {
    TokenKind   kind;
    Span        span;
    const char *text;    /* 标识符/数字/标点的原文（驻留）；其它为 NULL */
    Value       value;   /* TK_INT / TK_FLOAT / TK_STR 的字面量值 */
} Token;

/* 关键字/标点的显示文本，例如 TK_LET -> "let"、TK_RBRACE -> "}" */
const char *token_kind_text(TokenKind kind);
/* 出错信息里使用的 token 显示：标识符/数字/字符串给原文（字符串带引号），关键字给关键字本身 */
const char *token_display(const Token *t);

typedef struct Lexer Lexer;

/* file 会被 ss_add 驻留；src 的所有权不转移（lexer 只读） */
Lexer *lexer_new(const char *file, const char *src, size_t len,
                 DiagList *diags, SourceSet *sources);
void   lexer_free(Lexer *lx);
Token  lexer_next(Lexer *lx);

#endif /* SIU_LEXER_H */
