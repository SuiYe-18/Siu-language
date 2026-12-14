/* Siu diagnostic model and rendering (docs/03 sections 2/4/5/6 hard contract)
 * This file only handles "construction + rendering"; it makes no semantic decisions.
 */
#include "diag.h"
#include "errors.h"
#include "common.h"
#include "utf8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>

#define SIU_MAX_DIAGS 1000

/* ========================================================================
 * Span / Phase
 * ======================================================================== */

Span span_make(const char *file, int line, int col, int end_line, int end_col) {
    Span s;
    s.file = file;
    s.line = line;
    s.col = col;
    s.end_line = end_line;
    s.end_col = end_col;
    return s;
}

Span span_none(void) {
    return span_make(NULL, 0, 0, 0, 0);
}

bool span_valid(Span s) {
    return s.file != NULL && s.line > 0 && s.col > 0;
}

const char *phase_name(Phase p) {
    switch (p) {
        case PH_LEX:      return "lex";
        case PH_PARSE:    return "parse";
        case PH_RESOLVE:  return "resolve";
        case PH_COMPILE:  return "compile";
        case PH_RUNTIME:  return "runtime";
        case PH_IO:       return "io";
        case PH_CLI:      return "cli";
        case PH_BYTECODE: return "bytecode";
        case PH_INTERNAL: return "internal";
    }
    return "internal";
}

/* ========================================================================
 * DiagList
 * ======================================================================== */

void dl_init(DiagList *dl) {
    if (dl) memset(dl, 0, sizeof *dl);
}

void dl_free(DiagList *dl) {
    if (!dl) return;
    for (int i = 0; i < (int)dl->len; i++) {
        Diagnostic *d = &dl->items[i];
        siu_free(d->message);
        siu_free(d->help);
        for (int k = 0; k < d->nnotes; k++) siu_free(d->notes[k]);
        siu_free(d->extra);
    }
    siu_free(dl->items);
    memset(dl, 0, sizeof *dl);
}

Diagnostic *dl_add(DiagList *dl, Severity sev, Phase ph, const char *code,
                   const char *fmt, ...) {
    if (!dl || !code || !fmt) return NULL;
    if (sev == SEV_ERROR) dl->total_errors++; else dl->total_warnings++;
    if (dl->len >= SIU_MAX_DIAGS) {
        dl->hard_capped = true;
        return NULL;
    }
    if (dl->len >= dl->cap) {
        size_t ncap = dl->cap ? dl->cap * 2 : 16;
        Diagnostic *p = (Diagnostic *)siu_realloc(dl->items, ncap * sizeof(Diagnostic));
        if (!p) return NULL;
        dl->items = p;
        dl->cap = ncap;
    }
    Diagnostic *d = &dl->items[dl->len++];
    memset(d, 0, sizeof *d);
    d->severity = sev;
    d->phase = ph;
    d->code = code;

    va_list ap;
    va_start(ap, fmt);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) need = 0;
    d->message = (char *)siu_malloc((size_t)need + 1);
    if (d->message) {
        va_start(ap, fmt);
        vsnprintf(d->message, (size_t)need + 1, fmt, ap);
        va_end(ap);
    } else {
        d->message = siu_strdup("");
    }
    if (sev == SEV_ERROR) dl->errors++; else dl->warnings++;
    return d;
}

int dl_error_count(const DiagList *dl)   { return dl ? dl->errors : 0; }
int dl_warning_count(const DiagList *dl) { return dl ? dl->warnings : 0; }

void diag_primary(Diagnostic *d, Span span, const char *label) {
    if (!d) return;
    d->primary.span = span;
    d->primary.label = label;
}

void diag_secondary(Diagnostic *d, Span span, const char *label) {
    if (!d || d->nsecondary >= 4) return;
    d->secondary[d->nsecondary].span = span;
    d->secondary[d->nsecondary].label = label;
    d->nsecondary++;
}

static char *vstrdup(const char *fmt, va_list ap) {
    va_list aq;
    va_copy(aq, ap);
    int need = vsnprintf(NULL, 0, fmt, aq);
    va_end(aq);
    if (need < 0) need = 0;
    char *p = (char *)siu_malloc((size_t)need + 1);
    if (!p) return siu_strdup("");
    vsnprintf(p, (size_t)need + 1, fmt, ap);
    return p;
}

void diag_help(Diagnostic *d, const char *fmt, ...) {
    if (!d || !fmt) return;
    va_list ap;
    va_start(ap, fmt);
    char *p = vstrdup(fmt, ap);
    va_end(ap);
    siu_free(d->help);
    d->help = p;
}

void diag_note(Diagnostic *d, const char *fmt, ...) {
    if (!d || !fmt || d->nnotes >= 3) return;
    va_list ap;
    va_start(ap, fmt);
    d->notes[d->nnotes++] = vstrdup(fmt, ap);
    va_end(ap);
}

void diag_trace_add(Diagnostic *d, const char *func, const char *file, int line, int col) {
    if (!d || d->ntrace >= 64) return;
    TraceFrame *f = &d->trace[d->ntrace++];
    f->func = func;
    f->file = file;
    f->line = line;
    f->col = col;
}

void diag_extra(Diagnostic *d, const char *key, const char *json_value) {
    if (!d || !key || !json_value) return;
    if (!d->extra) {
        size_t n = strlen(key) + strlen(json_value) + 8;
        char *p = (char *)siu_malloc(n);
        if (!p) return;
        snprintf(p, n, "{\"%s\":%s}", key, json_value);
        d->extra = p;
        return;
    }
    size_t old = strlen(d->extra);
    size_t add = strlen(key) + strlen(json_value) + 8;
    char *p = (char *)siu_realloc(d->extra, old + add);
    if (!p) return;
    d->extra = p;
    snprintf(p + old - 1, add, ",\"%s\":%s}", key, json_value);
}

/* ========================================================================
 * SourceSet
 * ======================================================================== */

typedef struct SrcEntry {
    char *path;
    char *text;
} SrcEntry;

struct SourceSet {
    SrcEntry *items;
    size_t    len;
    size_t    cap;
    char     *root;
};

SourceSet *ss_new(void) {
    SourceSet *s = (SourceSet *)siu_calloc(1, sizeof *s);
    return s;
}

void ss_free(SourceSet *ss) {
    if (!ss) return;
    for (size_t i = 0; i < ss->len; i++) {
        siu_free(ss->items[i].path);
        siu_free(ss->items[i].text);
    }
    siu_free(ss->items);
    siu_free(ss->root);
    siu_free(ss);
}

const char *ss_add(SourceSet *ss, const char *path, const char *text, size_t len) {
    if (!ss || !path || !text) return NULL;
    for (size_t i = 0; i < ss->len; i++) {
        if (strcmp(ss->items[i].path, path) == 0) return ss->items[i].path;
    }
    if (ss->len >= ss->cap) {
        size_t ncap = ss->cap ? ss->cap * 2 : 8;
        SrcEntry *p = (SrcEntry *)siu_realloc(ss->items, ncap * sizeof(SrcEntry));
        if (!p) return NULL;
        ss->items = p;
        ss->cap = ncap;
    }
    SrcEntry *e = &ss->items[ss->len];
    e->path = siu_strdup(path);
    e->text = (char *)siu_malloc(len + 1);
    if (!e->path || !e->text) {
        siu_free(e->path);
        siu_free(e->text);
        return NULL;
    }
    memcpy(e->text, text, len);
    e->text[len] = '\0';
    ss->len++;
    return e->path;
}

const char *ss_text(SourceSet *ss, const char *path) {
    if (!ss || !path) return NULL;
    for (size_t i = 0; i < ss->len; i++) {
        if (strcmp(ss->items[i].path, path) == 0) return ss->items[i].text;
    }
    return NULL;
}

void ss_set_root(SourceSet *ss, const char *root) {
    if (!ss) return;
    siu_free(ss->root);
    ss->root = root ? siu_strdup(root) : NULL;
}

const char *ss_root(SourceSet *ss) {
    return ss ? ss->root : NULL;
}

size_t ss_count(const SourceSet *ss) {
    return ss ? ss->len : 0;
}

/* ========================================================================
 * Rendering helpers: display column / line model
 * ======================================================================== */

static int cp_disp_width(uint32_t cp) {
    if (cp < 0x80) return 1;
    if ((cp >= 0x1100 && cp <= 0x115F) ||
        (cp >= 0x2E80 && cp <= 0x303E) ||
        (cp >= 0x3040 && cp <= 0x33FF) ||
        (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) ||
        (cp >= 0xA000 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) ||
        (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) ||
        (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6)) return 2;
    return 1;
}

typedef struct {
    char   exp[4096];     /* line text after tab expansion */
    size_t exp_len;
    int    ncp;
    int    cp_disp[1024]; /* 1-based display column of each code point */
    size_t cp_off[1024];  /* byte offset of each code point in exp */
    int    total_disp;    /* next display column after the line end */
} LineModel;

static void model_line(const char *line, size_t len, LineModel *m) {
    memset(m, 0, sizeof *m);
    size_t at = 0;
    int disp = 1;
    while (at < len && m->ncp < 1023) {
        uint32_t cp;
        size_t next = at + 1;
        if (!utf8_decode_at(line, len, at, &cp, &next)) {
            cp = '?';
            next = at + 1;
        }
        m->cp_disp[m->ncp] = disp;
        m->cp_off[m->ncp] = m->exp_len;
        if (cp == '\t') {
            int pad = 4 - ((disp - 1) % 4);
            for (int k = 0; k < pad && m->exp_len < 4095; k++) {
                m->exp[m->exp_len++] = ' ';
            }
            disp += pad;
        } else {
            for (size_t b = at; b < next && m->exp_len < 4095; b++) {
                m->exp[m->exp_len++] = line[b];
            }
            disp += cp_disp_width(cp);
        }
        m->ncp++;
        at = next;
    }
    m->total_disp = disp;
    m->exp[m->exp_len] = '\0';
}

/* Byte offset in exp for the 1-based display column col */
static size_t exp_offset_of(const LineModel *m, int col) {
    if (col <= 1) return 0;
    for (int i = 0; i < m->ncp; i++) {
        if (m->cp_disp[i] >= col) return m->cp_off[i];
    }
    return m->exp_len;
}

/* Map the 1-based code-point column cpcol to its display column; clamp out-of-range to the line end */
static int disp_of_cpcol(const LineModel *m, int cpcol) {
    int idx = cpcol - 1;
    if (idx < 0) return 1;
    if (idx >= m->ncp) return m->total_disp;
    return m->cp_disp[idx];
}

static const char *line_at(const char *text, size_t tlen, int want, size_t *len_out) {
    int cur = 1;
    size_t i = 0;
    while (i < tlen) {
        size_t s = i;
        while (i < tlen && text[i] != '\n') i++;
        if (cur == want) {
            size_t l = i - s;
            if (l > 0 && text[i - 1] == '\r') l--;
            *len_out = l;
            return text + s;
        }
        if (i >= tlen) break;
        i++;
        cur++;
    }
    *len_out = 0;
    return NULL;
}

static const char *read_file_to_ss(SourceSet *ss, const char *full_path) {
    FILE *f = fopen(full_path, "rb");
    if (!f) return NULL;
    char buf[8192];
    size_t cap = 4096, len = 0;
    char *text = (char *)siu_malloc(cap);
    if (!text) { fclose(f); return NULL; }
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (len + n + 1 > cap) {
            while (len + n + 1 > cap) cap *= 2;
            char *t2 = (char *)siu_realloc(text, cap);
            if (!t2) { siu_free(text); fclose(f); return NULL; }
            text = t2;
        }
        memcpy(text + len, buf, n);
        len += n;
    }
    fclose(f);
    text[len] = '\0';
    (void)ss_add(ss, full_path, text, len);
    /* Returns the text content (not the path); a later ss_text(full_path) hits directly */
    const char *registered = ss_text(ss, full_path);
    siu_free(text);
    return registered;
}

static const char *resolve_source(SourceSet *ss, const char *root,
                                  const char *path, size_t *len_out) {
    if (!ss || !path) return NULL;
    const char *t = ss_text(ss, path);
    if (t) { *len_out = strlen(t); return t; }
    if (root && *root) {
        char buf[1204];
        snprintf(buf, sizeof buf, "%s/%s", root, path);
        t = ss_text(ss, buf);
        if (t) { *len_out = strlen(t); return t; }
        /* D2: actually read from disk using root + relative path and register it */
        t = read_file_to_ss(ss, buf);
        if (t) { *len_out = strlen(t); return t; }
    }
    /* Fallback: whether or not --source-root was passed, read and register path directly
     * (relative to CWD / absolute path). Otherwise a relative path such as examples\xxx.siu would be wrongly reported as "source unavailable" in native-backend diagnostics. */
    t = read_file_to_ss(ss, path);
    if (t) { *len_out = strlen(t); return t; }
    return NULL;
}

static int digits_of(int n) {
    int w = 1;
    while (n >= 10) { n /= 10; w++; }
    return w;
}

/* ========================================================================
 * Line fragment collection
 * ======================================================================== */

typedef struct {
    int line_no;
    bool ellipsis;
    struct { int cp_start; int cp_end; char mark; const char *label; } sp[8];
    int nsp;
} Row;

static Row *row_find(Row *rows, int *n, int cap, int line) {
    for (int i = 0; i < *n; i++) {
        if (rows[i].line_no == line) return &rows[i];
    }
    if (*n >= cap) return NULL;
    Row *r = &rows[(*n)++];
    r->line_no = line;
    r->nsp = 0;
    r->ellipsis = false;
    return r;
}

static void row_add_sp(Row *r, int cp_start, int cp_end, char mark, const char *label) {
    if (!r || r->nsp >= 8) return;
    r->sp[r->nsp].cp_start = cp_start;
    r->sp[r->nsp].cp_end = cp_end;
    r->sp[r->nsp].mark = mark;
    r->sp[r->nsp].label = label;
    r->nsp++;
}

/* ========================================================================
 * JSON output
 * ======================================================================== */

static void json_esc(FILE *out, const char *s) {
    fputc('"', out);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
                case '"':  fputs("\\\"", out); break;
                case '\\': fputs("\\\\", out); break;
                case '\n': fputs("\\n", out); break;
                case '\t': fputs("\\t", out); break;
                case '\r': fputs("\\r", out); break;
                default:
                    if (*p < 0x20) fprintf(out, "\\u%04X", (unsigned)*p);
                    else fputc((int)*p, out);
            }
        }
    }
    fputc('"', out);
}

static void render_json(const Diagnostic *d, FILE *out) {
    fprintf(out, "{\"schema_version\":1,\"severity\":\"%s\",\"phase\":\"%s\",\"code\":",
            d->severity == SEV_ERROR ? "error" : "warning", phase_name(d->phase));
    json_esc(out, d->code);
    fputs(",\"message\":", out);
    json_esc(out, d->message);

    fputs(",\"primary\":{", out);
    if (span_valid(d->primary.span)) {
        fputs("\"file\":", out);
        json_esc(out, d->primary.span.file);
        fprintf(out, ",\"line\":%d,\"column\":%d,\"end_line\":%d,\"end_column\":%d,\"label\":",
                d->primary.span.line, d->primary.span.col,
                d->primary.span.end_line, d->primary.span.end_col);
        if (d->primary.label) json_esc(out, d->primary.label);
        else fputs("null", out);
    } else {
        fputs("\"file\":\"\",\"line\":0,\"column\":0,\"end_line\":0,\"end_column\":0,\"label\":null", out);
    }
    fputs("},\"secondary\":[", out);
    for (int i = 0; i < d->nsecondary; i++) {
        const Span *s = &d->secondary[i].span;
        if (i) fputc(',', out);
        fputs("{\"file\":", out);
        json_esc(out, s->file ? s->file : "");
        fprintf(out, ",\"line\":%d,\"column\":%d,\"end_line\":%d,\"end_column\":%d,\"label\":",
                s->line, s->col, s->end_line, s->end_col);
        if (d->secondary[i].label) json_esc(out, d->secondary[i].label);
        else fputs("null", out);
        fputc('}', out);
    }
    fputs("],\"help\":", out);
    if (d->help) json_esc(out, d->help); else fputs("null", out);

    fputs(",\"notes\":[", out);
    for (int i = 0; i < d->nnotes && i < 3; i++) {
        if (i) fputc(',', out);
        json_esc(out, d->notes[i]);
    }
    fputs("],\"trace\":[", out);
    for (int i = 0; i < d->ntrace; i++) {
        const TraceFrame *f = &d->trace[i];
        if (i) fputc(',', out);
        fputs("{\"function\":", out);
        json_esc(out, f->func ? f->func : "");
        fputs(",\"file\":", out);
        json_esc(out, f->file ? f->file : "");
        fprintf(out, ",\"line\":%d,\"column\":%d}", f->line, f->col);
    }
    fputs("],\"extra\":", out);
    fputs(d->extra ? d->extra : "{}", out);
    fputs("}\n", out);
}

/* ========================================================================
 * Text rendering
 * ======================================================================== */

static void print_gutter_line(FILE *out, bool color, int w, const char *body) {
    /* body already includes the trailing newline; gutter = empty slot (w+1 columns) + "| " */
    if (color) fputs(SIU_C_GUTTER, out);
    for (int i = 0; i < w + 1; i++) fputc(' ', out);
    fputs("|", out);
    if (color) fputs(SIU_C_RESET, out);
    fputs(body, out);
}

static void print_code_gutter(FILE *out, bool color, int w, int line_no) {
    if (color) fputs(SIU_C_GUTTER, out);
    fputc(' ', out);
    for (int i = digits_of(line_no); i < w; i++) fputc(' ', out);
    fprintf(out, "%d", line_no);
    fputs(" |", out);
    if (color) fputs(SIU_C_RESET, out);
    fputc(' ', out);
}

static void render_text(const Diagnostic *d, const RenderOpts *ro, FILE *out) {
    bool color = ro->color;
    const char *sev = d->severity == SEV_ERROR ? "error" : "warning";

    if (color) fputs(d->severity == SEV_ERROR ? SIU_C_ERROR : SIU_C_WARN, out);
    fprintf(out, "%s", sev);
    if (color) fputs(SIU_C_RESET, out);
    fprintf(out, "[%s]: %s\n", d->code ? d->code : "", d->message ? d->message : "");

    bool have_loc = span_valid(d->primary.span);
    Row rows[4];
    int nrows = 0;
    bool source_missing = false;

    if (have_loc) {
        fprintf(out, "  --> %s:%d:%d\n",
                d->primary.span.file, d->primary.span.line, d->primary.span.col);

        /* Collect line fragments */
        if (d->primary.span.end_line > d->primary.span.line) {
            Row *r0 = row_find(rows, &nrows, 4, d->primary.span.line);
            row_add_sp(r0, d->primary.span.col, 0x7fffffff, '^', d->primary.label);
            if (nrows < 4) {
                Row *re = &rows[nrows++];
                re->line_no = d->primary.span.end_line;
                re->nsp = 0;
                re->ellipsis = true;
            }
            Row *r1 = row_find(rows, &nrows, 4, d->primary.span.end_line);
            row_add_sp(r1, d->primary.span.col, d->primary.span.end_col, '^', d->primary.label);
        } else {
            Row *r = row_find(rows, &nrows, 4, d->primary.span.line);
            row_add_sp(r, d->primary.span.col, d->primary.span.end_col, '^', d->primary.label);
        }
        for (int i = 0; i < d->nsecondary; i++) {
            const Span *s = &d->secondary[i].span;
            if (!span_valid(*s)) continue;
            Row *r = row_find(rows, &nrows, 4, s->line);
            row_add_sp(r, s->col, s->end_col, '-', d->secondary[i].label);
        }

        /* Fetch the source */
        size_t tlen = 0;
        const char *text = resolve_source(ro->sources, ro->source_root,
                                          d->primary.span.file, &tlen);
        if (!text) {
            source_missing = true;
        } else if (nrows > 0) {
            /* Compute the window (based on the primary Span's starting line) */
            LineModel pm;
            size_t pl = 0;
            const char *ptext = line_at(text, tlen, rows[0].line_no, &pl);
            if (!ptext) {
                source_missing = true;
            } else {
                model_line(ptext, pl, &pm);
                int ps = disp_of_cpcol(&pm, d->primary.span.col);
                int total_cols = pm.total_disp - 1;

                int win_start = 1;
                int win_width = 160;
                bool left_ell = false;
                bool right_ell = false;
                if (ps <= 160) {
                    win_start = 1;
                    if (total_cols > 160) { win_width = 160; right_ell = true; }
                    else win_width = total_cols;
                } else {
                    win_start = ps - 20;
                    win_width = 140;
                    left_ell = true;
                }
                if (win_width < 1) win_width = 1;

                int max_line = 0;
                for (int i = 0; i < nrows; i++) {
                    if (!rows[i].ellipsis && rows[i].line_no > max_line) max_line = rows[i].line_no;
                }
                int w = digits_of(max_line);

                /* Empty gutter header row */
                print_gutter_line(out, color, w, " \n");

                char buf[2200];
                for (int i = 0; i < nrows; i++) {
                    Row *r = &rows[i];
                    if (r->ellipsis) {
                        if (color) fputs(SIU_C_GUTTER, out);
                        for (int sp = 0; sp < w + 1; sp++) fputc(' ', out);
                        fputs("...", out);
                        if (color) fputs(SIU_C_RESET, out);
                        fputc('\n', out);
                        continue;
                    }
                    size_t ll = 0;
                    const char *lt = line_at(text, tlen, r->line_no, &ll);
                    LineModel m;
                    if (!lt) { source_missing = true; break; }
                    model_line(lt, ll, &m);

                    /* Code line */
                    print_code_gutter(out, color, w, r->line_no);
                    size_t o0 = exp_offset_of(&m, win_start);
                    size_t o1 = exp_offset_of(&m, win_start + win_width);
                    if (left_ell) fputs("…", out);
                    fwrite(m.exp + o0, 1, o1 - o0, out);
                    if (right_ell) fputs("…", out);
                    fputc('\n', out);

                    /* Caret line */
                    print_gutter_line(out, color, w, " ");
                    for (int c = 0; c < win_width; c++) buf[c] = ' ';
                    for (int s = 0; s < r->nsp; s++) {
                        int a = disp_of_cpcol(&m, r->sp[s].cp_start) - win_start;
                        int b = disp_of_cpcol(&m, r->sp[s].cp_end) - win_start;
                        if (b <= a) b = a + 1;
                        if (a < 0) a = 0;
                        if (b > win_width) b = win_width;
                        for (int c = a; c < b; c++) buf[c] = r->sp[s].mark;
                    }
                    fwrite(buf, 1, (size_t)win_width, out);
                    fputc('\n', out);

                    /* Label rows: collect first (ascending by starting column) */
                    typedef struct { int rel; const char *text; } Lab;
                    Lab labs[8];
                    int nl = 0;
                    for (int s = 0; s < r->nsp; s++) {
                        if (!r->sp[s].label) continue;
                        int rel = disp_of_cpcol(&m, r->sp[s].cp_start) - win_start;
                        if (rel < 0) rel = 0;
                        labs[nl].rel = rel;
                        labs[nl].text = r->sp[s].label;
                        nl++;
                    }
                    for (int a = 0; a < nl; a++) {
                        for (int b = a + 1; b < nl; b++) {
                            if (labs[b].rel < labs[a].rel) {
                                Lab t = labs[a]; labs[a] = labs[b]; labs[b] = t;
                            }
                        }
                    }
                    if (nl > 0) {
                        /* First row: all | */
                        print_gutter_line(out, color, w, " ");
                        for (int c = 0; c < win_width; c++) buf[c] = ' ';
                        for (int k = 0; k < nl; k++) buf[labs[k].rel] = '|';
                        fwrite(buf, 1, (size_t)win_width, out);
                        fputc('\n', out);
                        /* From the rightmost label leftward: unprinted labels still draw | */
                        for (int k = nl - 1; k >= 0; k--) {
                            print_gutter_line(out, color, w, " ");
                            for (int c = 0; c < win_width; c++) buf[c] = ' ';
                            for (int j = 0; j < k; j++) buf[labs[j].rel] = '|';
                            int copy_to = labs[k].rel;
                            size_t tl = strlen(labs[k].text);
                            if (labs[k].rel + (int)tl > win_width) tl = (size_t)(win_width - labs[k].rel);
                            memcpy(buf + labs[k].rel, labs[k].text, tl);
                            if (copy_to + (int)tl < win_width) buf[copy_to + (int)tl] = ' ';
                            fwrite(buf, 1, (size_t)win_width, out);
                            fputc('\n', out);
                        }
                    }
                }
                if (!source_missing) {
                    /* Closing empty gutter row */
                    print_gutter_line(out, color, w, " \n");
                }
            }
        }
        if (source_missing && have_loc) {
            if (color) fputs(SIU_C_NOTE, out);
            if (ro->source_root && *ro->source_root) {
                fprintf(out, "   = note: source unavailable: file not found in the SourceSet or at \"%s/%s\"",
                        ro->source_root, d->primary.span.file);
            } else {
                fprintf(out, "   = note: source unavailable: \"%s\" not found (use --source-root to specify the source root directory)",
                        d->primary.span.file);
            }
            if (color) fputs(SIU_C_RESET, out);
            fputc('\n', out);
        }
    }

    if (d->help) {
        if (color) fputs(SIU_C_HELP, out);
        fprintf(out, "   = help: %s", d->help);
        if (color) fputs(SIU_C_RESET, out);
        fputc('\n', out);
    }
    int nshow = d->nnotes < 3 ? d->nnotes : 3;
    for (int i = 0; i < nshow; i++) {
        if (color) fputs(SIU_C_NOTE, out);
        fprintf(out, "   = note: %s", d->notes[i] ? d->notes[i] : "");
        if (color) fputs(SIU_C_RESET, out);
        fputc('\n', out);
    }
    if (d->ntrace > 0) {
        fputs("   = stack trace:\n", out);
        int limit = ro->trace ? d->ntrace : (d->ntrace > 12 ? 8 : d->ntrace);
        for (int i = 0; i < limit; i++) {
            const TraceFrame *f = &d->trace[i];
            fprintf(out, "       at %s (%s:%d:%d)\n",
                    f->func ? f->func : "?",
                    f->file ? f->file : "?", f->line, f->col);
        }
        if (!ro->trace && d->ntrace > 12) {
            fprintf(out, "       … %d more frames (use --trace to see all)\n", d->ntrace - 8);
        }
    }
}

void diag_render_one(const Diagnostic *d, const RenderOpts *ro, FILE *out) {
    if (!d || !ro || !out) return;
    if (ro->json) render_json(d, out);
    else render_text(d, ro, out);
}

int diag_render_all(const DiagList *dl, const RenderOpts *ro, FILE *out) {
    if (!dl || !ro || !out) return 0;
    int cap = ro->max_errors > 0 ? ro->max_errors : 20;
    int shown = 0;
    bool first = true;

    for (int i = 0; i < (int)dl->len; i++) {
        const Diagnostic *d = &dl->items[i];
        if (d->severity != SEV_ERROR) continue;
        if (shown >= cap) continue;
        if (!first && !ro->json) fputc('\n', out);
        first = false;
        diag_render_one(d, ro, out);
        shown++;
    }

    int te = dl->total_errors > 0 ? dl->total_errors : dl->errors;
    int tw = dl->total_warnings > 0 ? dl->total_warnings : dl->warnings;
    if (shown < te) {
        Diagnostic s;
        memset(&s, 0, sizeof s);
        s.severity = SEV_ERROR;
        s.phase = PH_COMPILE;
        s.code = SIU_E0404;
        s.message = (char *)"Too many diagnostics; rendering stopped";
        char note[320];
        snprintf(note, sizeof note, "Total: %d errors, %d warnings; %d shown", te, tw, shown);
        s.notes[0] = note;
        s.nnotes = 1;
        if (!first && !ro->json) fputc('\n', out);
        first = false;
        diag_render_one(&s, ro, out);
        shown++;
    }

    if (!ro->no_warn) {
        for (int i = 0; i < (int)dl->len; i++) {
            const Diagnostic *d = &dl->items[i];
            if (d->severity != SEV_WARNING) continue;
            if (!first && !ro->json) fputc('\n', out);
            first = false;
            diag_render_one(d, ro, out);
            shown++;
        }
    } else if (dl->warnings > 0 && !ro->quiet) {
        fprintf(out, "siu: %d warning(s) hidden with --no-warn\n", dl->warnings);
    }
    return shown;
}
