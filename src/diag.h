/* Siu diagnostic model and rendering (docs/03 hard contract)
 * This file only handles "construction + rendering"; it makes no semantic decisions.
 */
#ifndef SIU_DIAG_H
#define SIU_DIAG_H

#include <stdio.h>
#include <stdbool.h>
#include <stdarg.h>
#include "status.h"

typedef enum Severity { SEV_ERROR = 0, SEV_WARNING = 1 } Severity;
typedef enum Phase {
    PH_LEX = 0, PH_PARSE, PH_RESOLVE, PH_COMPILE,
    PH_RUNTIME, PH_IO, PH_CLI, PH_BYTECODE, PH_INTERNAL
} Phase;

const char *phase_name(Phase p);       /* "lex"/"parse"/... for JSON */

typedef struct Span {
    const char *file;      /* interned string, 1-based line and column */
    int         line;
    int         col;
    int         end_line;
    int         end_col;   /* exclusive right end (column + length) */
} Span;

Span span_make(const char *file, int line, int col, int end_line, int end_col);
Span span_none(void);
bool span_valid(Span s);

typedef struct Label {
    Span        span;
    const char *label;     /* may be NULL */
} Label;

typedef struct TraceFrame {
    const char *func;
    const char *file;
    int         line;
    int         col;
} TraceFrame;

typedef struct Diagnostic {
    Severity severity;
    Phase    phase;
    const char *code;      /* interned string, e.g. "SIU-E0501" */
    char    *message;
    char    *help;         /* may be NULL */

    char    *notes[3];
    int      nnotes;

    Label    primary;
    Label    secondary[4];
    int      nsecondary;

    TraceFrame trace[64];
    int        ntrace;

    char    *extra;        /* prebuilt JSON object text, e.g. {"operator":"+"}; may be NULL */
} Diagnostic;

typedef struct DiagList {
    Diagnostic *items;
    int         len;
    int         cap;
    int         errors;
    int         warnings;
    int         total_errors;        /* true total (including those not recorded after hitting the hard cap) */
    int         total_warnings;
    int         suppressed_warnings; /* number of warnings hidden by --no-warn (counted while rendering) */
    bool        hard_capped;         /* reached SIU_MAX_DIAGS */
} DiagList;

void        dl_init(DiagList *dl);
void        dl_free(DiagList *dl);
/* NULL means the hard cap (SIU_MAX_DIAGS) has been reached; the caller should stop producing diagnostics */
Diagnostic *dl_add(DiagList *dl, Severity sev, Phase ph, const char *code,
                   const char *fmt, ...);
int         dl_error_count(const DiagList *dl);
int         dl_warning_count(const DiagList *dl);

void diag_primary(Diagnostic *d, Span span, const char *label);
void diag_secondary(Diagnostic *d, Span span, const char *label);
void diag_help(Diagnostic *d, const char *fmt, ...);
void diag_note(Diagnostic *d, const char *fmt, ...);
void diag_trace_add(Diagnostic *d, const char *func, const char *file, int line, int col);
/* key is output verbatim; json_value must be a valid JSON fragment (number/string/true/false/null) */
void diag_extra(Diagnostic *d, const char *key, const char *json_value);

/* ---- source cache ---- */
typedef struct SourceSet SourceSet;

SourceSet  *ss_new(void);
void        ss_free(SourceSet *ss);
/* Register a source text; returns the interned path string (for Span use). Returns NULL on failure. */
const char *ss_add(SourceSet *ss, const char *path, const char *text, size_t len);
const char *ss_text(SourceSet *ss, const char *path);   /* returns NULL if not registered */
void        ss_set_root(SourceSet *ss, const char *root);
const char *ss_root(SourceSet *ss);
size_t      ss_count(const SourceSet *ss);

/* ---- rendering ---- */
typedef struct RenderOpts {
    bool        color;        /* already decided from --color/NO_COLOR/TTY */
    bool        json;         /* JSONL output to out */
    bool        no_warn;      /* hide warnings and print "N hidden" */
    bool        quiet;        /* hide warnings without the "N hidden" note (REPL) */
    bool        trace;        /* runtime frames carry local variables */
    int         max_errors;   /* <=0 uses the default 20 */
    const char *source_root;
    SourceSet  *sources;
} RenderOpts;

/* Render all diagnostics to out (usually stderr). Returns the number of diagnostics actually rendered.
 * When max_errors is exceeded, append an SIU-E0404 summary (including the true totals). */
int  diag_render_all(const DiagList *dl, const RenderOpts *ro, FILE *out);
/* Render one diagnostic (for unit tests/wrappers) */
void diag_render_one(const Diagnostic *d, const RenderOpts *ro, FILE *out);

/* Common color constants (used only when ro->color is true) */
#define SIU_C_RESET   "\x1b[0m"
#define SIU_C_ERROR   "\x1b[1;31m"
#define SIU_C_WARN    "\x1b[1;33m"
#define SIU_C_GUTTER  "\x1b[1;34m"
#define SIU_C_HELP    "\x1b[1;32m"
#define SIU_C_NOTE    "\x1b[1;36m"

#endif /* SIU_DIAG_H */
