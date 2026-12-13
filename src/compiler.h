/* Siu compile entry: source -> module graph -> bytecode Program (docs/01 section 3)
 * Returns NULL when there are error-level diagnostics, and callers must never
 * write a .siuc file (N2).
 */
#ifndef SIU_COMPILER_H
#define SIU_COMPILER_H

#include "bytecode.h"
#include "diag.h"
#include "resolver.h"

Program *siu_compile_entry(const char *entry_path, DiagList *diags, SourceSet *sources);

#endif /* SIU_COMPILER_H */
