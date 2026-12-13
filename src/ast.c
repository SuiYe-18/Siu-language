/* Siu AST block allocator (docs/07 sec 3: the AST is released all at once via arena).
 *
 * The AstArena header is frozen in ast.h; only blocks/nblocks/cap are exposed.
 * Therefore the per-block cursor state lives in each block header and does not occupy AstArena fields.
 */
#include "ast.h"
#include "common.h"

#include <stdint.h>
#include <string.h>

#define AST_BLOCK_MIN 4096u
#define AST_ALIGN     16u

typedef struct AstBlockHdr {
    size_t cap;          /* usable bytes in the data region */
    size_t used;         /* bytes used in the data region */
    char   data[];
} AstBlockHdr;

static size_t align_up(size_t n) {
    return (n + (AST_ALIGN - 1u)) & ~(size_t)(AST_ALIGN - 1u);
}

AstArena *ast_arena_new(void) {
    AstArena *ar = (AstArena *)siu_calloc(1, sizeof(AstArena));
    return ar;
}

void ast_arena_free(AstArena *ar) {
    if (!ar) return;
    for (int i = 0; i < ar->nblocks; i++) {
        siu_free(ar->blocks[i]);
    }
    siu_free(ar->blocks);
    siu_free(ar);
}

void *ast_alloc(AstArena *ar, size_t n) {
    if (!ar) return NULL;
    n = align_up(n);

    /* Try to carve space from the last block */
    if (ar->nblocks > 0) {
        AstBlockHdr *last = (AstBlockHdr *)ar->blocks[ar->nblocks - 1];
        if (last->used + n <= last->cap) {
            void *p = last->data + last->used;
            last->used += n;
            return p;
        }
    }

    /* Open a new block: large enough for this request, so a big allocation never fails to fit the default block */
    size_t want = n > AST_BLOCK_MIN ? n : AST_BLOCK_MIN;
    AstBlockHdr *blk = (AstBlockHdr *)siu_malloc(sizeof(AstBlockHdr) + want);
    if (!blk) return NULL;
    blk->cap = want;
    blk->used = n;

    /* Register in the blocks array */
    if (ar->nblocks >= ar->cap) {
        int newcap = ar->cap < 4 ? 4 : ar->cap * 2;
        void **nb = (void **)siu_realloc(ar->blocks, (size_t)newcap * sizeof(void *));
        if (!nb) {
            siu_free(blk);
            return NULL;
        }
        ar->blocks = nb;
        ar->cap = newcap;
    }
    ar->blocks[ar->nblocks++] = (void *)blk;

    void *p = blk->data;
    return p;
}

Node *ast_new(AstArena *ar, NodeKind kind, Span span) {
    Node *nd = (Node *)ast_alloc(ar, sizeof(Node));
    if (!nd) return NULL;
    memset(nd, 0, sizeof(*nd));
    nd->kind = kind;
    nd->span = span;
    return nd;
}

Node **ast_items_new(AstArena *ar, size_t n) {
    if (n == 0) n = 1; /* even an empty items array gets a valid pointer; the caller reads by nitems */
    Node **arr = (Node **)ast_alloc(ar, n * sizeof(Node *));
    if (!arr) return NULL;
    for (size_t i = 0; i < n; i++) arr[i] = NULL;
    return arr;
}

const char *node_kind_name(NodeKind k) {
    switch (k) {
        case N_PROGRAM:    return "program";
        case N_BLOCK:      return "block";
        case N_LET:        return "let";
        case N_FN_DECL:    return "fn_decl";
        case N_IF:         return "if";
        case N_WHILE:      return "while";
        case N_FOR:        return "for";
        case N_RETURN:     return "return";
        case N_BREAK:      return "break";
        case N_CONTINUE:   return "continue";
        case N_IMPORT:     return "import";
        case N_EXPORT:     return "export";
        case N_EXPR_STMT:  return "expr_stmt";
        case N_ASSIGN:     return "assign";
        case N_BINARY:     return "binary";
        case N_UNARY:      return "unary";
        case N_CALL:       return "call";
        case N_INDEX:      return "index";
        case N_FIELD:      return "field";
        case N_IDENT:      return "ident";
        case N_LITERAL:    return "literal";
        case N_LIST_LIT:   return "list_lit";
        case N_MAP_LIT:    return "map_lit";
        case N_FN_EXPR:    return "fn_expr";
    }
    return "unknown";
}
