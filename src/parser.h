/* Siu parser entry point (docs/02 section 4)
 * The parser handles error recovery: it reports multiple diagnostics in one pass
 * and does not stop at the first error.
 */
#ifndef SIU_PARSER_H
#define SIU_PARSER_H

#include <stddef.h>
#include "ast.h"
#include "diag.h"
#include "common.h"

/* Parse the whole source file and build the N_PROGRAM node. Never returns NULL
 * (the top-level node is always created).
 * All syntax errors are written to diags; callers use dl_error_count() to
 * determine success. */
Node *parse_program(AstArena *ar, const char *file, const char *src, size_t len,
                    DiagList *diags, SourceSet *sources, StrPool *pool);

#endif /* SIU_PARSER_H */
