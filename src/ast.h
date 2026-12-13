/* Siu AST (sole contract between parser and resolver/compiler)
 *
 * Node field meanings (follow verbatim; cross-file collaboration relies on this table):
 *   N_PROGRAM  items=top-level statements; fninfo=module scope; exports/nexports=export table
 *   N_BLOCK    items=statement list
 *   N_LET      name=variable name; a=initializer expression; flag=whether exported; sym_index=slot number
 *   N_FN_DECL  name=function name; items=parameters (N_IDENT); b=function body (N_BLOCK); flag=export; fninfo
 *   N_IF       a=condition; b=then block (N_BLOCK); c=else block / N_IF / NULL
 *   N_WHILE    a=condition; b=loop body
 *   N_FOR      name=loop variable; a=iterable expression; b=loop body
 *   N_RETURN   a=return value expression, or NULL
 *   N_BREAK / N_CONTINUE  no child nodes
 *   N_IMPORT   name=binding name; a=N_LITERAL(path string); flag=true means a built-in module name form
 *   N_EXPORT   a=N_FN_DECL or N_LET
 *   N_EXPR_STMT a=expression
 *   N_ASSIGN   a=assignment target (N_IDENT/N_INDEX/N_FIELD); b=right-hand value
 *   N_BINARY   op=operator TokenKind; a=left; b=right
 *   N_UNARY    op=TK_MINUS/TK_NOT; a=operand
 *   N_CALL     a=callee; items=arguments
 *   N_INDEX    a=container; b=index expression
 *   N_FIELD    a=container; name=field name
 *   N_IDENT    name=identifier; sym_kind/sym_index filled in by resolver
 *   N_LITERAL  lit=literal value
 *   N_LIST_LIT items=elements
 *   N_MAP_LIT  items=[k0,v0,k1,v1,...]; k must be N_LITERAL(str)
 *   N_FN_EXPR  items=parameters; b=function body; fninfo
 */
#ifndef SIU_AST_H
#define SIU_AST_H

#include <stddef.h>
#include <stdbool.h>
#include "diag.h"
#include "value.h"
#include "lexer.h"

typedef struct Node Node;
typedef struct AstArena AstArena;
typedef struct FnScopeInfo FnScopeInfo;

typedef enum NodeKind {
    N_PROGRAM = 0,
    N_BLOCK,
    N_LET,
    N_FN_DECL,
    N_IF,
    N_WHILE,
    N_FOR,
    N_RETURN,
    N_BREAK,
    N_CONTINUE,
    N_IMPORT,
    N_EXPORT,
    N_EXPR_STMT,
    N_ASSIGN,
    N_BINARY,
    N_UNARY,
    N_CALL,
    N_INDEX,
    N_FIELD,
    N_IDENT,
    N_LITERAL,
    N_LIST_LIT,
    N_MAP_LIT,
    N_FN_EXPR
} NodeKind;

/* Symbol kind filled in by resolver */
typedef enum SymKind {
    SYM_NONE = 0,
    SYM_LOCAL,
    SYM_UPVAL,
    SYM_BUILTIN      /* sym_index = 0..11 index of the 12 built-ins */
} SymKind;

typedef struct UpvalDescInfo {
    bool from_local;   /* true=captures a local slot of the parent frame; false=passes through an upvalue of the parent closure */
    int  index;
} UpvalDescInfo;

struct FnScopeInfo {
    int            nparams;
    int            nlocals;
    int            nupvals;
    UpvalDescInfo *upvals;
    bool          *boxed;      /* length nlocals: this slot is captured by an inner function and must be boxed */
};

typedef struct ExportRec {
    const char *name;
    int         slot;
} ExportRec;

struct Node {
    NodeKind        kind;
    Span            span;
    Node           *a;
    Node           *b;
    Node           *c;
    Node          **items;
    int             nitems;
    const char     *name;
    Value           lit;
    TokenKind       op;
    bool            flag;

    /* resolver annotations */
    int             sym_kind;
    int             sym_index;
    FnScopeInfo    *fninfo;

    /* N_PROGRAM only */
    ExportRec      *exports;
    int             nexports;
};

struct AstArena {
    void **blocks;
    int    nblocks;
    int    cap;
};

AstArena *ast_arena_new(void);
void      ast_arena_free(AstArena *ar);
Node     *ast_new(AstArena *ar, NodeKind kind, Span span);
Node    **ast_items_new(AstArena *ar, size_t n);
void     *ast_alloc(AstArena *ar, size_t n);

const char *node_kind_name(NodeKind k);

#endif /* SIU_AST_H */
