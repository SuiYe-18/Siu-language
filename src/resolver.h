/* Siu 名字解析与模块图（docs/02 §5–§6, docs/07 §2）
 *
 * 职责：作用域/重复声明/未定义名/break/continue/return 位置、import 图与循环引入、
 * export 表、W0301（未使用）/W0302（不可达）/W0303（遮蔽）。
 * 解析完成后，每个 N_IDENT 的 sym_kind/sym_index 已填写，每个函数节点的 fninfo
 * 已填写（槽数、上值描述、装箱标记），编译器直接使用。
 */
#ifndef SIU_RESOLVER_H
#define SIU_RESOLVER_H

#include <stddef.h>
#include <stdbool.h>
#include "ast.h"
#include "diag.h"
#include "common.h"

typedef struct ModuleUnit {
    char       *path;          /* 源码路径（相对或绝对，由调用方给出） */
    char       *dir;           /* 目录部分，用于相对 import */
    char       *name;          /* 模块名（入口为 "main"） */
    char       *source;        /* 源码文本（UTF-8，无 BOM） */
    size_t      source_len;
    Node       *ast;
    AstArena   *arena;
    int         index;         /* 在本图内的序号 */
    int         state;         /* 0 未访问 / 1 访问中 / 2 完成 */
    bool        is_entry;
    bool        is_builtin;    /* import math 这类内置模块 */
    const char *builtin_name;
    ExportRec  *exports;
    int         nexports;
} ModuleUnit;

typedef struct ModuleGraph ModuleGraph;

/* 加载入口及其全部 import，逐个解析（parse + resolve）。
 * 入口文件读不到时返回 NULL（E0601 已记入 diags）；语法/语义错误不返回 NULL，
 * 调用方用 dl_error_count(diags) 判断。 */
ModuleGraph *resolver_build_graph(const char *entry_path, DiagList *diags,
                                  SourceSet *sources);

void        module_graph_free(ModuleGraph *g);
size_t      mg_count(const ModuleGraph *g);
ModuleUnit *mg_at(const ModuleGraph *g, size_t index);
ModuleUnit *mg_entry(const ModuleGraph *g);
ModuleUnit *mg_find_by_path(const ModuleGraph *g, const char *path);
ModuleUnit *mg_find_builtin(const ModuleGraph *g, const char *name);

#endif /* SIU_RESOLVER_H */
