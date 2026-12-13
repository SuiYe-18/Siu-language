/* Siu name resolution and module graph (docs/02 section 5-6, docs/07 section 2)
 *
 * Responsibilities: scope / duplicate declarations / undefined names /
 * break/continue/return placement, the import graph and circular imports,
 * export tables, and W0301 (unused) / W0302 (unreachable) / W0303 (shadowing).
 * After resolution, every N_IDENT has sym_kind/sym_index filled, and every
 * function node has fninfo filled (slot count, upvalue descriptions, boxing
 * flags); the compiler consumes these directly.
 */
#ifndef SIU_RESOLVER_H
#define SIU_RESOLVER_H

#include <stddef.h>
#include <stdbool.h>
#include "ast.h"
#include "diag.h"
#include "common.h"

typedef struct ModuleUnit {
    char       *path;          /* source path (relative or absolute, supplied by the caller) */
    char       *dir;           /* directory portion, used for relative imports */
    char       *name;          /* module name ("main" for the entry) */
    char       *source;        /* source text (UTF-8, no BOM) */
    size_t      source_len;
    Node       *ast;
    AstArena   *arena;
    int         index;         /* index within this graph */
    int         state;         /* 0 unvisited / 1 visiting / 2 done */
    bool        is_entry;
    bool        is_builtin;    /* built-in module such as import math */
    const char *builtin_name;
    ExportRec  *exports;
    int         nexports;
} ModuleUnit;

typedef struct ModuleGraph ModuleGraph;

/* Load the entry and all its imports, resolving them one by one (parse +
 * resolve). Returns NULL when the entry file cannot be read (E0601 already
 * recorded in diags); syntax / semantic errors do not return NULL, and the
 * caller checks dl_error_count(diags) to decide. */
ModuleGraph *resolver_build_graph(const char *entry_path, DiagList *diags,
                                  SourceSet *sources);

void        module_graph_free(ModuleGraph *g);
size_t      mg_count(const ModuleGraph *g);
ModuleUnit *mg_at(const ModuleGraph *g, size_t index);
ModuleUnit *mg_entry(const ModuleGraph *g);
ModuleUnit *mg_find_by_path(const ModuleGraph *g, const char *path);
ModuleUnit *mg_find_builtin(const ModuleGraph *g, const char *name);

#endif /* SIU_RESOLVER_H */
