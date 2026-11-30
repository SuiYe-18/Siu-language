/* Siu AST 分块分配器（docs/07 §3：AST 用 arena 一次性释放）。
 *
 * AstArena 头部在 ast.h 中冻结，只暴露 blocks/nblocks/cap。
 * 因此块自身的游标信息存在每个块的头部里，不占用 AstArena 字段。
 */
#include "ast.h"
#include "common.h"

#include <stdint.h>
#include <string.h>

#define AST_BLOCK_MIN 4096u
#define AST_ALIGN     16u

typedef struct AstBlockHdr {
    size_t cap;          /* data 区可用字节数 */
    size_t used;         /* data 区已用字节数 */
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

    /* 尝试在最后一个块里划出空间 */
    if (ar->nblocks > 0) {
        AstBlockHdr *last = (AstBlockHdr *)ar->blocks[ar->nblocks - 1];
        if (last->used + n <= last->cap) {
            void *p = last->data + last->used;
            last->used += n;
            return p;
        }
    }

    /* 新开一块：至少能装下这次申请，避免大块永远装不进默认块 */
    size_t want = n > AST_BLOCK_MIN ? n : AST_BLOCK_MIN;
    AstBlockHdr *blk = (AstBlockHdr *)siu_malloc(sizeof(AstBlockHdr) + want);
    if (!blk) return NULL;
    blk->cap = want;
    blk->used = n;

    /* 登记到 blocks 数组 */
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
    if (n == 0) n = 1; /* 空 items 也给一个合法指针，调用方按 nitems 读取 */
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
