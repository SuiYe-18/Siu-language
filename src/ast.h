/* Siu AST（parser 与 resolver/compiler 之间唯一契约）
 *
 * 节点字段含义（务必逐字遵守，跨文件协作靠这张表）：
 *   N_PROGRAM  items=顶层语句; fninfo=模块作用域; exports/nexports=导出表
 *   N_BLOCK    items=语句列表
 *   N_LET      name=变量名; a=初始化表达式; flag=是否 export; sym_index=槽号
 *   N_FN_DECL  name=函数名; items=参数(N_IDENT); b=函数体(N_BLOCK); flag=export; fninfo
 *   N_IF       a=条件; b=then 块(N_BLOCK); c=else 块/N_IF/NULL
 *   N_WHILE    a=条件; b=循环体
 *   N_FOR      name=循环变量; a=可迭代表达式; b=循环体
 *   N_RETURN   a=返回值表达式或 NULL
 *   N_BREAK / N_CONTINUE  无子节点
 *   N_IMPORT   name=绑定名; a=N_LITERAL(路径字符串); flag=true 表示内置模块名形式
 *   N_EXPORT   a=N_FN_DECL 或 N_LET
 *   N_EXPR_STMT a=表达式
 *   N_ASSIGN   a=赋值目标(N_IDENT/N_INDEX/N_FIELD); b=右值
 *   N_BINARY   op=运算符 TokenKind; a=左; b=右
 *   N_UNARY    op=TK_MINUS/TK_NOT; a=操作数
 *   N_CALL     a=被调用者; items=实参
 *   N_INDEX    a=容器; b=下标表达式
 *   N_FIELD    a=容器; name=字段名
 *   N_IDENT    name=标识符; sym_kind/sym_index 由 resolver 填写
 *   N_LITERAL  lit=字面量值
 *   N_LIST_LIT items=元素
 *   N_MAP_LIT  items=[k0,v0,k1,v1,...]，k 必须是 N_LITERAL(str)
 *   N_FN_EXPR  items=参数; b=函数体; fninfo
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

/* resolver 填写的符号类别 */
typedef enum SymKind {
    SYM_NONE = 0,
    SYM_LOCAL,
    SYM_UPVAL,
    SYM_BUILTIN      /* sym_index = 12 个内建的序号 0..11 */
} SymKind;

typedef struct UpvalDescInfo {
    bool from_local;   /* true=捕获父帧局部槽；false=透传父闭包上值 */
    int  index;
} UpvalDescInfo;

struct FnScopeInfo {
    int            nparams;
    int            nlocals;
    int            nupvals;
    UpvalDescInfo *upvals;
    bool          *boxed;      /* 长度 nlocals：该槽被内层函数捕获，需要装箱 */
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

    /* resolver 注解 */
    int             sym_kind;
    int             sym_index;
    FnScopeInfo    *fninfo;

    /* 仅 N_PROGRAM 使用 */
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
