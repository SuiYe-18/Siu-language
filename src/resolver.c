/* Siu name resolution and the module graph (docs/02 §5–§6, docs/03 §3.3, docs/07 §2)
 *
 * Responsibilities:
 *   - recursively load the entry and its imports (UTF-8/BOM/64MiB/relative paths/whitelist/import cycles)
 *   - per-module lexical scope resolution: duplicate declarations, undefined names, break/continue/return placement, export placement
 *   - closures capture by reference: captured slots get marked boxed, upvalues built on the standard chain (from_local or a pass-through parent upvalue)
 *   - W0301 (unused) / W0302 (unreachable) / W0303 (shadowing)
 *   - fill in sym_kind/sym_index for every N_IDENT, fninfo for every function node, and the module exports
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <wchar.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#include <dirent.h>
#endif
#include <errno.h>

#include "common.h"
#include "ast.h"
#include "diag.h"
#include "resolver.h"
#include "errors.h"
#include "utf8.h"
#include "parser.h"
#include "value.h"
#include "lexer.h"
#include "stdlib.h"
#include "siu/version.h"

#define SIU_MAX_SRC_BYTES (64u * 1024u * 1024u)

struct ModuleGraph {
    ModuleUnit **units;
    int          count;
    int          cap;
    StrPool     *pool;
    DiagList    *diags;
    SourceSet   *sources;
    ModuleUnit **loadstack;
    int          loaddepth;
    int          loadcap;
};

/* ================= small helpers ================= */

static Diagnostic *mk_diag(DiagList *dl, Severity sev, Phase ph, const char *code,
                           Span sp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char buf[768];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    Diagnostic *d = dl_add(dl, sev, ph, code, "%s", buf);
    if (d && span_valid(sp)) diag_primary(d, sp, NULL);
    return d;
}

static void *oom_note(DiagList *dl)
{
    Diagnostic *d = dl_add(dl, SEV_ERROR, PH_INTERNAL, SIU_E9000, "out of memory");
    if (d) diag_note(d, "this is a defect in Siu, not a problem with your code");
    return NULL;
}

#ifdef _WIN32
static wchar_t *to_wide(const char *s)
{
    size_t n = strlen(s);
    wchar_t *w = siu_malloc((n + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    size_t at = 0, wi = 0;
    while (at < n && wi < n) {
        uint32_t cp = 0xFFFDu;
        size_t next = at + 1;
        (void)utf8_decode_at(s, n, at, &cp, &next);
        w[wi++] = (wchar_t)cp;
        at = next;
    }
    w[wi] = 0;
    return w;
}
#endif /* _WIN32 */

static unsigned char *read_whole(const char *path, size_t *out_len, DiagList *dl)
{
#ifdef _WIN32
    wchar_t *w = to_wide(path);
    if (!w) { oom_note(dl); return NULL; }
    FILE *f = _wfopen(w, L"rb");
    siu_free(w);
#else
    FILE *f = fopen(path, "rb");
#endif
    if (!f) {
        Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, SIU_E0601,
                               "cannot read file '%s'", path);
        if (d) {
            diag_help(d, "check that the path is correct, the file exists and you can read it");
            diag_note(d, "system error: %s", strerror(errno));
        }
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, SIU_E0602,
                               "failed to read '%s': cannot determine the file length", path);
        if (d) diag_help(d, "the path points at a character device (such as CON/COM1) or a pipe, which does not support random reads; pass a regular file");
        return NULL;
    }
    long sz = ftell(f);
    rewind(f);
    if (sz < 0) {
        fclose(f);
        Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, SIU_E0602,
                               "failed to read '%s': cannot determine the file length", path);
        if (d) diag_help(d, "the path points at a character device or a pipe, which does not support random reads; pass a regular file");
        return NULL;
    }
    if ((unsigned long)sz > SIU_MAX_SRC_BYTES) {
        fclose(f);
        Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, SIU_E0602,
               "file '%s' is too large (%ld bytes, limit %u bytes)",
               path, sz, (unsigned)SIU_MAX_SRC_BYTES);
        if (d) diag_help(d, "split the file or raise the compile limit");
        return NULL;
    }
    unsigned char *buf = siu_malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return oom_note(dl); }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) {
        siu_free(buf);
        Diagnostic *d = dl_add(dl, SEV_ERROR, PH_IO, SIU_E0602,
               "failed to read '%s': read only %zu / %ld bytes", path, rd, sz);
        if (d) diag_help(d, "the file was truncated or replaced after it was opened; check that no other process is rewriting it");
        return NULL;
    }
    buf[rd] = 0;
    *out_len = rd;
    return buf;
}

static bool is_sep(char c) { return c == '/' || c == '\\'; }

static void split_dir_base(const char *path, char **dir, char **base)
{
    const char *slash = strrchr(path, '/');
    const char *bs = strrchr(path, '\\');
    const char *sep = NULL;
    if (slash && bs) sep = (slash > bs) ? slash : bs;
    else sep = slash ? slash : bs;
    if (!sep) {
        *dir = siu_strdup("");
        *base = siu_strdup(path);
    } else {
        *dir = siu_strndup(path, (size_t)(sep - path));
        *base = siu_strdup(sep + 1);
    }
}

static char *join_normalize(const char *dir, const char *rel)
{
    size_t cap = strlen(dir) + 1 + strlen(rel) + 1;
    char *tmp = siu_malloc(cap);
    if (!tmp) return NULL;
    /* When rel is itself an absolute path (drive letter D:/... or a leading slash /... \...), dir must not be prepended,
     * otherwise "D:/a/b.siu" turns into "<dir>/D:/a/b.siu" and the module is never found. */
    bool rel_abs = (rel[0] && rel[1] == ':') ||
                   (rel[0] == '/' || rel[0] == '\\');
    tmp[0] = 0;
    if (!rel_abs && dir[0]) {
        strcpy(tmp, dir);
        if (!is_sep(dir[strlen(dir) - 1])) strcat(tmp, "/");
    }
    strcat(tmp, rel);

    char **segs = siu_malloc(sizeof(char *) * (cap / 2 + 2));
    int nseg = 0;
    if (!segs) { siu_free(tmp); return NULL; }
    char *p = tmp;
    while (*p) {
        while (is_sep(*p)) p++;
        if (!*p) break;
        char *start = p;
        while (*p && !is_sep(*p)) p++;
        /* separators are replaced by NUL for good: segs[i] must be a standalone NUL-terminated segment */
        if (*p) { *p = 0; p++; }
        if (strcmp(start, ".") == 0) {
            /* skip */
        } else if (strcmp(start, "..") == 0 && nseg > 0 &&
                   strcmp(segs[nseg - 1], "..") != 0) {
            nseg--;
        } else {
            segs[nseg++] = start;
        }
    }
    size_t outlen = 1;
    for (int i = 0; i < nseg; i++) outlen += strlen(segs[i]) + 2;
    char *out = siu_malloc(outlen + 1);
    if (!out) { siu_free(segs); siu_free(tmp); return NULL; }
    out[0] = 0;
    /* a drive-letter path (D:\a\b) must normalize to "D:/a/b", never "/D:/a/b" -
     * the latter is not a valid Windows path and would break every relative import under an absolute entry path. */
    bool drive = (strlen(tmp) >= 2 && tmp[1] == ':');
    bool rooted = !drive && (tmp[0] == '/' || tmp[0] == '\\');
    if (rooted) strcat(out, "/");
    for (int i = 0; i < nseg; i++) {
        if (i > 0 || rooted) strcat(out, "/");
        strcat(out, segs[i]);
    }
    if (nseg == 0) strcpy(out, ".");
    siu_free(segs);
    siu_free(tmp);
    return out;
}

static int levenshtein(const char *a, const char *b, int k)
{
    size_t na = strlen(a), nb = strlen(b);
    if (na > nb) { const char *t = a; a = b; b = t; size_t x = na; na = nb; nb = x; }
    if ((int)(nb - na) > k) return k + 1;
    int *prev = siu_malloc(sizeof(int) * (nb + 1));
    int *cur = siu_malloc(sizeof(int) * (nb + 1));
    if (!prev || !cur) { siu_free(prev); siu_free(cur); return k + 1; }
    for (size_t j = 0; j <= nb; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= na; i++) {
        cur[0] = (int)i;
        int best = (int)i;
        for (size_t j = 1; j <= nb; j++) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int m = prev[j - 1] + cost;
            int t2 = prev[j] + 1;
            int t3 = cur[j - 1] + 1;
            if (t2 < m) m = t2;
            if (t3 < m) m = t3;
            cur[j] = m;
            if (m < best) best = m;
        }
        int *sw = prev; prev = cur; cur = sw;
        if (best > k) { siu_free(prev); siu_free(cur); return k + 1; }
    }
    int r = prev[nb];
    siu_free(prev);
    siu_free(cur);
    return r;
}

static const char *nearest_in_dir(const char *dir, const char *basename,
                                  char *dst, size_t dstcap)
{
    dst[0] = 0;
#ifdef _WIN32
    wchar_t wpat[2100];
    {
        wchar_t *w = to_wide(dir);
        if (!w) return NULL;
        size_t dl = wcslen(w);
        if (dl + 2 >= 2090) { siu_free(w); return NULL; }
        wcsncpy(wpat, w, 2080);
        wpat[dl] = is_sep(dir[dl - 1]) ? L'*' : L'/';
        wpat[dl + (is_sep(dir[dl - 1]) ? 0 : 1)] = L'*';
        wpat[dl + (is_sep(dir[dl - 1]) ? 1 : 2)] = 0;
        siu_free(w);
    }
    struct _wfinddatai64_t fd;
    intptr_t h = _wfindfirsti64(wpat, &fd);
    if (h == -1) return NULL;
    int best = 4;
    do {
        if (fd.name[0] == L'.') continue;
        char name[512];
        size_t wn = wcstombs(name, fd.name, sizeof name - 1);
        if (wn == (size_t)-1) continue;
        name[wn] = 0;
        int d = levenshtein(basename, name, best);
        if (d < best) {
            best = d;
            snprintf(dst, dstcap, "%.*s", (int)(dstcap > 1 ? dstcap - 1 : 0), name);
        }
    } while (_wfindnexti64(h, &fd) == 0);
    _findclose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return NULL;
    int best = 4;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        int dd = levenshtein(basename, ent->d_name, best);
        if (dd < best) {
            best = dd;
            snprintf(dst, dstcap, "%s", ent->d_name);
        }
    }
    closedir(d);
#endif
    return dst[0] ? dst : NULL;
}

/* ================= module graph ================= */

void module_graph_free_unit(ModuleUnit *u)
{
    if (!u) return;
    siu_free(u->path);
    siu_free(u->dir);
    siu_free(u->name);
    siu_free(u->source);
    if (u->arena) ast_arena_free(u->arena);
    siu_free(u->exports);
    siu_free(u);
}

static ModuleUnit *mg_push(ModuleGraph *g, const char *path, const char *dir,
                           const char *name, bool is_entry)
{
    if (g->count >= g->cap) {
        int ncap = g->cap ? g->cap * 2 : 8;
        ModuleUnit **nu = siu_realloc(g->units, sizeof(ModuleUnit *) * (size_t)ncap);
        if (!nu) { oom_note(g->diags); return NULL; }
        g->units = nu; g->cap = ncap;
    }
    ModuleUnit *u = siu_calloc(1, sizeof(ModuleUnit));
    if (!u) { oom_note(g->diags); return NULL; }
    u->path = siu_strdup(path);
    u->dir = siu_strdup(dir ? dir : "");
    u->name = siu_strdup(name);
    u->index = g->count;
    u->is_entry = is_entry;
    if (!u->path || !u->dir || !u->name) {
        module_graph_free_unit(u);
        oom_note(g->diags);
        return NULL;
    }
    g->units[g->count++] = u;
    return u;
}

static ModuleUnit *make_builtin(ModuleGraph *g, const char *name)
{
    ModuleUnit *u = mg_push(g, name, "", name, false);
    if (!u) return NULL;
    u->is_builtin = true;
    u->builtin_name = name;
    u->state = 2;
    return u;
}

static void report_cycle(ModuleGraph *g, ModuleUnit *start, Span at, DiagList *dl)
{
    char chain[1024];
    chain[0] = 0;
    int start_at = -1;
    for (int i = 0; i < g->loaddepth; i++)
        if (g->loadstack[i] == start) { start_at = i; break; }
    if (start_at < 0) start_at = 0;
    size_t off = 0;
    for (int i = start_at; i < g->loaddepth; i++)
        off += (size_t)snprintf(chain + off, sizeof chain - off, "%s%s",
                                i == start_at ? "" : " → ",
                                g->loadstack[i]->path);
    snprintf(chain + off, sizeof chain - off, " → %s", start->path);
    mk_diag(dl, SEV_ERROR, PH_RESOLVE, SIU_E0307, at,
            "import cycle detected: %s", chain);
}

static void load_imports_of(ModuleGraph *g, ModuleUnit *u, DiagList *dl);

static void load_imports_of(ModuleGraph *g, ModuleUnit *u, DiagList *dl)
{
    if (!u->ast) return;
    for (int i = 0; i < u->ast->nitems; i++) {
        Node *s = u->ast->items[i];
        if (s->kind != N_IMPORT) continue;

        if (s->flag) {
            const char *mname = s->name;
            if (s->a && s->a->kind == N_LITERAL && s->a->lit.type == V_STR)
                mname = s->a->lit.as.s->data;
            if (!stdlib_module_exists(mname)) {
                Diagnostic *d = mk_diag(dl, SEV_ERROR, PH_RESOLVE, SIU_E0306,
                                        s->span, "cannot find module '%s'", mname);
                if (d) {
                    size_t n = 0;
                    const char *const *names = stdlib_module_names(&n);
                    char list[512];
                    size_t off = 0;
                    for (size_t k = 0; k < n && off < sizeof list - 8; k++)
                        off += (size_t)snprintf(list + off, sizeof list - off,
                                                "%s%s", k ? " " : "", names[k]);
                    diag_help(d, "the built-in modules are only these: %s", list);
                }
                continue;
            }
#ifndef _WIN32
            /* The Linux build ships no Win32 multimedia: audio/input/game are
             * deliberately absent, so say that instead of failing later on
             * "unknown function audio.play". */
            if (stdlib_module_count(mname) == 0) {
                Diagnostic *d = mk_diag(dl, SEV_ERROR, PH_RESOLVE, SIU_E0306,
                                        s->span,
                                        "the module '%s' is not available in this build", mname);
                if (d) {
                    diag_help(d, "audio, input and game are Windows-only in Siu 0.2.1; "
                                 "the Linux build provides io, fs, os and net instead");
                }
                continue;
            }
#endif
            ModuleUnit *b = mg_find_builtin(g, mname);
            if (!b) b = make_builtin(g, mname);
        } else {
            if (!s->a || s->a->kind != N_LITERAL || s->a->lit.type != V_STR) continue;
            const char *rel = s->a->lit.as.s->data;
            size_t rl = strlen(rel);
            if (rl < 4 || strcmp(rel + rl - 4, ".siu") != 0) {
                Diagnostic *d = mk_diag(dl, SEV_ERROR, PH_RESOLVE, SIU_E0306,
                                        s->span, "cannot find module '%s'", rel);
                if (d) diag_help(d, "a file module path must end with .siu");
                continue;
            }
            char *resolved = join_normalize(u->dir, rel);
            if (!resolved) { oom_note(dl); continue; }
            ModuleUnit *ex = mg_find_by_path(g, resolved);
            if (ex) {
                if (ex->state == 1) report_cycle(g, ex, s->span, dl);
                siu_free(resolved);
                continue;
            }
            /* existence pre-check: a missing file reports E0306 (with the search path and the closest path) */
            {
#ifdef _WIN32
                wchar_t *wr = to_wide(resolved);
                bool exists = wr && _waccess(wr, 0) == 0;
                if (wr) siu_free(wr);
#else
                bool exists = access(resolved, R_OK) == 0;
#endif
                if (!exists) {
                    Diagnostic *d = mk_diag(dl, SEV_ERROR, PH_RESOLVE, SIU_E0306,
                                            s->span, "cannot find module '%s'", rel);
                    if (d) {
                        diag_note(d, "paths searched: %s", resolved);
                        char near[256];
                        if (nearest_in_dir(u->dir, rel, near, sizeof near))
                            diag_note(d, "closest path: %s", near);
                    }
                    siu_free(resolved);
                    continue;
                }
            }
            size_t src_len = 0;
            unsigned char *raw = read_whole(resolved, &src_len, dl);
            if (!raw) { siu_free(resolved); continue; }
            size_t bom = 0;
            if (src_len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) bom = 3;
            size_t bad = utf8_validate(raw + bom, src_len - bom);
            if (bad != 0) {
                mk_diag(dl, SEV_ERROR, PH_LEX, SIU_E0106, span_none(),
                        "the source file is not valid UTF-8 (byte %zu)", bad + bom + 1);
                siu_free(raw); siu_free(resolved);
                continue;
            }
            char *base = NULL;
            {
                const char *slash = strrchr(resolved, '/');
                const char *bs = strrchr(resolved, '\\');
                const char *q = slash > bs ? slash : bs;
                base = siu_strdup(q ? q + 1 : resolved);
                size_t bl = strlen(base);
                if (bl > 4) base[bl - 4] = 0;
            }
            char *ndir = NULL, *nbase = NULL;
            split_dir_base(resolved, &ndir, &nbase);
            siu_free(nbase);
            ModuleUnit *nu = mg_push(g, resolved, ndir, base, false);
            siu_free(base);
            siu_free(ndir);
            if (!nu) { siu_free(raw); siu_free(resolved); continue; }

            const char *fpath = ss_add(g->sources, resolved,
                                       (const char *)raw + bom, src_len - bom);
            nu->source = siu_strndup((const char *)raw + bom, src_len - bom);
            nu->source_len = src_len - bom;
            nu->arena = ast_arena_new();
            if (!nu->source || !nu->arena) {
                oom_note(dl);
                siu_free(raw); siu_free(resolved);
                continue;
            }
            nu->state = 1;
            if (g->loaddepth >= g->loadcap) {
                int nc = g->loadcap ? g->loadcap * 2 : 8;
                ModuleUnit **nl = siu_realloc(g->loadstack, sizeof(ModuleUnit *) * (size_t)nc);
                if (!nl) { oom_note(dl); siu_free(raw); siu_free(resolved); continue; }
                g->loadstack = nl; g->loadcap = nc;
            }
            g->loadstack[g->loaddepth++] = nu;
            nu->ast = parse_program(nu->arena, fpath ? fpath : resolved,
                                    nu->source, nu->source_len, dl,
                                    g->sources, g->pool);
            load_imports_of(g, nu, dl);
            g->loaddepth--;
            nu->state = 2;
            siu_free(raw);
            siu_free(resolved);
        }
    }
}

/* ================= name resolution ================= */

typedef struct Slot {
    const char *name;
    Span        decl;
    int         slot;
    bool        read;
} Slot;

typedef struct Scope {
    Slot *s; int n, cap;
    int  *h;            /* open-addressing hash: h[i] = slot index+1 (0 means empty), keyed by identifier name */
    int   hcap;         /* power of two */
} Scope;

typedef struct RFn {
    struct RFn    *parent;
    FnScopeInfo   *info;
    Scope         *sc;  int nsc, capsc;
    int            next_slot;
    UpvalDescInfo *upv; int nupv, capupv;
    bool          *box;
    int            boxcap;
    bool           loc_overflowed;  /* E0401 already reported; avoids flooding the output */
} RFn;

typedef struct ImpBind { int slot; ModuleUnit *u; } ImpBind;

/* Store a locator for a declared slot instead of a Slot*:
 * Scope.s[] is moved by realloc on later declare calls, so a cached Slot* becomes
 * a use-after-realloc (which shows up as a nondeterministic 0xC0000005 on larger programs).
 * Use RFn* + scope index + slot index and re-address through the current pointer at cleanup. */
typedef struct UsedRec {
    struct RFn *f;
    int         sc;
    int         idx;
} UsedRec;

typedef struct RSt {
    DiagList    *diags;
    ModuleGraph *g;
    ModuleUnit  *mod;
    int          loop_depth;
    RFn         *mod_frame;
    void       **trk;  int ntrk, captrk;
    UsedRec     *used; int nused, capused;
    ImpBind     *imps; int nimp, capimp;
    ExportRec   *exps; int nexps, capexps;
} RSt;

static void sc_push(RFn *f)
{
    if (f->nsc >= f->capsc) {
        int nc = f->capsc ? f->capsc * 2 : 4;
        Scope *ns = siu_realloc(f->sc, sizeof(Scope) * (size_t)nc);
        if (!ns) return;
        f->sc = ns; f->capsc = nc;
    }
    /* slot reuse: the previous (already popped) scope has its s/h cleared, so the used walk can spot stale records by s==NULL.
     * The old s/h still point at allocated memory (freed with the frame cleanup, see below); no free here, to keep the release order unchanged. */
    f->sc[f->nsc].s = NULL;
    f->sc[f->nsc].n = 0;
    f->sc[f->nsc].cap = 0;
    f->sc[f->nsc].h = NULL;
    f->sc[f->nsc].hcap = 0;
    f->nsc++;
}

static void sc_pop(RFn *f)
{
    if (f->nsc > 0) f->nsc--;
}

static void *trk(RSt *st, void *p)
{
    if (!p) return NULL;
    if (st->ntrk >= st->captrk) {
        int nc = st->captrk ? st->captrk * 2 : 16;
        void **nt = siu_realloc(st->trk, sizeof(void *) * (size_t)nc);
        if (!nt) { siu_free(p); return NULL; }
        st->trk = nt; st->captrk = nc;
    }
    st->trk[st->ntrk++] = p;
    return p;
}

static RFn *fn_push(RSt *st, RFn *parent)
{
    RFn *f = trk(st, siu_calloc(1, sizeof(RFn)));
    if (!f) return NULL;
    f->parent = parent;
    f->info = siu_calloc(1, sizeof(FnScopeInfo));
    if (!f->info) { oom_note(st->diags); return NULL; }
    sc_push(f);
    return f;
}

static Scope *innermost(RFn *f) { return &f->sc[f->nsc - 1]; }

/* ---- one open-addressing hash per scope: duplicate checks and name lookups drop to O(1).
 * The old code scanned s[] linearly, so N same-scope lets were O(N^2) (66000 lets took 4 minutes).
 * The hash stores only "slot index+1" (0 = empty); slots are never removed, so no tombstones are needed. */
static uint32_t scope_hashof(const char *name)
{
    uint32_t h = 2166136261u;
    for (const char *p = name; *p; p++) {
        h ^= (unsigned char)*p;
        h *= 16777619u;
    }
    return h;
}

static void scope_rehash(Scope *sc, int newcap)
{
    int *nh = (int *)siu_calloc((size_t)newcap, sizeof(int));
    if (!nh) return; /* fall back to no acceleration (lookups still use the linear scan) */
    int *old = sc->h;
    int oldcap = sc->hcap;
    sc->h = nh;
    sc->hcap = newcap;
    uint32_t mask = (uint32_t)(newcap - 1);
    for (int i = 0; i < oldcap; i++) {
        int idx1 = old[i];
        if (idx1 == 0) continue;
        uint32_t h = scope_hashof(sc->s[idx1 - 1].name) & mask;
        while (sc->h[h] != 0) h = (h + 1u) & mask;
        sc->h[h] = idx1;
    }
    siu_free(old);
}

/* Returns the slot index, or -1 when not found. */
static int scope_find_slot(const Scope *sc, const char *name)
{
    if (sc->hcap == 0 || sc->n == 0) return -1;
    uint32_t mask = (uint32_t)(sc->hcap - 1);
    uint32_t h = scope_hashof(name) & mask;
    for (int step = 0; step < sc->hcap; step++) {
        int idx1 = sc->h[h];
        if (idx1 == 0) return -1;
        if (strcmp(sc->s[idx1 - 1].name, name) == 0) return idx1 - 1;
        h = (h + 1u) & mask;
    }
    return -1;
}

static void scope_insert_slot(Scope *sc, const char *name, int slot_index)
{
    /* grow when the load factor exceeds 0.7; if calloc fails keep the old table (at most one accelerator entry is lost) */
    if (sc->hcap == 0 || sc->n * 10 >= sc->hcap * 7) {
        int want = sc->hcap ? sc->hcap * 2 : 8;
        scope_rehash(sc, want);
    }
    if (sc->hcap == 0) return;
    uint32_t mask = (uint32_t)(sc->hcap - 1);
    uint32_t h = scope_hashof(name) & mask;
    while (sc->h[h] != 0) h = (h + 1u) & mask;
    sc->h[h] = slot_index + 1;
}

static Slot *fn_find(RFn *f, const char *name)
{
    for (int s = f->nsc - 1; s >= 0; s--) {
        int idx = scope_find_slot(&f->sc[s], name);
        if (idx >= 0) return &f->sc[s].s[idx];
    }
    return NULL;
}

static Slot *fn_find_outer(RFn *f, const char *name)
{
    for (int s = f->nsc - 2; s >= 0; s--) {
        int idx = scope_find_slot(&f->sc[s], name);
        if (idx >= 0) return &f->sc[s].s[idx];
    }
    return NULL;
}

static void box_slot(RFn *f, int slot)
{
    if (slot >= f->boxcap) {
        int nc = f->boxcap ? f->boxcap * 2 : 8;
        while (nc <= slot) nc *= 2;
        bool *nb = siu_realloc(f->box, sizeof(bool) * (size_t)nc);
        if (!nb) return;
        memset(nb + f->boxcap, 0, sizeof(bool) * (size_t)(nc - f->boxcap));
        f->box = nb; f->boxcap = nc;
    }
    f->box[slot] = true;
}

static bool is_ident_name(const char *name)
{
    if (!name || !*name) return false;
    unsigned char c = (unsigned char)name[0];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')) return false;
    for (const char *p = name + 1; *p; p++) {
        c = (unsigned char)*p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

static int declare(RSt *st, RFn *f, const char *name, Span sp, bool is_import)
{
    if (stdlib_builtin_index(name) >= 0) {
        Diagnostic *d = mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0302, sp,
                                "'%s' is a reserved built-in function name and cannot be declared", name);
        if (d) diag_help(d, "pick another name, for example '%s_x'", name);
        return -1;
    }
    if (is_import) {
        if (fn_find(f, name)) {
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0312, sp,
                    "the introduced name '%s' conflicts with an existing declaration", name);
            return -1;
        }
    } else {
        Scope *in = innermost(f);
        int dup = scope_find_slot(in, name);
        if (dup >= 0) {
            Diagnostic *d = mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0302, sp,
                                    "'%s' is declared twice in this scope", name);
            if (d) diag_note(d, "first declared at %s:%d:%d",
                             in->s[dup].decl.file,
                             in->s[dup].decl.line, in->s[dup].decl.col);
            return -1;
        }
        if (fn_find_outer(f, name))
            mk_diag(st->diags, SEV_WARNING, PH_RESOLVE, SIU_W0303, sp,
                    "'%s' shadows a variable of the same name in an outer scope", name);
    }
    int slot = f->next_slot++;
    if (slot >= SIU_MAX_LOCALS) {
        /* Report E0401 gracefully before writing the slot; never build 66000 slots and crash later in the compiler.
         * Report once per function; later repeated failures return -1 silently so the diagnostics do not explode. */
        if (!f->loc_overflowed) {
            f->loc_overflowed = true;
            mk_diag(st->diags, SEV_ERROR, PH_COMPILE, SIU_E0401, sp,
                    "too many locals (%d, limit %d)", slot + 1, SIU_MAX_LOCALS);
        }
        f->next_slot--;
        return -1;
    }
    if (innermost(f)->n >= innermost(f)->cap) {
        int nc = innermost(f)->cap ? innermost(f)->cap * 2 : 4;
        Slot *ns = siu_realloc(innermost(f)->s, sizeof(Slot) * (size_t)nc);
        if (!ns) { oom_note(st->diags); return -1; }
        innermost(f)->s = ns;
        innermost(f)->cap = nc;
    }
    Slot sl;
    sl.name = name;
    sl.decl = sp;
    sl.slot = slot;
    sl.read = false;
    int sc_idx = f->nsc - 1;
    int slot_idx = innermost(f)->n;
    innermost(f)->s[slot_idx] = sl;
    innermost(f)->n++;
    scope_insert_slot(innermost(f), name, slot_idx);

    if (st->nused >= st->capused) {
        int nc = st->capused ? st->capused * 2 : 16;
        UsedRec *nu = siu_realloc(st->used, sizeof(UsedRec) * (size_t)nc);
        if (!nu) { oom_note(st->diags); return -1; }
        st->used = nu; st->capused = nc;
    }
    st->used[st->nused++] = (UsedRec){ f, sc_idx, slot_idx };
    return slot;
}

typedef struct { bool found; int kind; int idx; } LR;

static LR rf_lookup(RSt *st, RFn *f, const char *name)
{
    Slot *sl = fn_find(f, name);
    if (sl) {
        sl->read = true;
        return (LR){ true, SYM_LOCAL, sl->slot };
    }
    if (f->parent) {
        LR pr = rf_lookup(st, f->parent, name);
        if (pr.found) {
            UpvalDescInfo d;
            if (pr.kind == SYM_LOCAL) {
                d.from_local = true;
                d.index = pr.idx;
                box_slot(f->parent, pr.idx);
            } else {
                d.from_local = false;
                d.index = pr.idx;
            }
            for (int i = 0; i < f->nupv; i++)
                if (f->upv[i].from_local == d.from_local && f->upv[i].index == d.index)
                    return (LR){ true, SYM_UPVAL, i };
            if (f->nupv >= f->capupv) {
                int nc = f->capupv ? f->capupv * 2 : 4;
                UpvalDescInfo *nu = siu_realloc(f->upv, sizeof(UpvalDescInfo) * (size_t)nc);
                if (!nu) { oom_note(st->diags); return (LR){ false, 0, 0 }; }
                f->upv = nu; f->capupv = nc;
            }
            f->upv[f->nupv++] = d;
            return (LR){ true, SYM_UPVAL, f->nupv - 1 };
        }
    }
    return (LR){ false, 0, 0 };
}

static const char *nearest_name(RFn *f, const char *name)
{
    const char *best = NULL;
    int bd = 3;
    for (RFn *c = f; c; c = c->parent) {
        for (int s = 0; s < c->nsc; s++)
            for (int i = 0; i < c->sc[s].n; i++) {
                int d = levenshtein(name, c->sc[s].s[i].name, bd);
                if (d < bd) { bd = d; best = c->sc[s].s[i].name; }
            }
    }
    return best;
}

static void res_expr(RSt *st, RFn *f, Node *e);
static void res_block(RSt *st, RFn *f, Node *b);
static void res_stmt(RSt *st, RFn *f, Node *s, bool top, bool *seen_ret);

static void res_fn_body(RSt *st, RFn *outer, Node *fnn)
{
    RFn *f = fn_push(st, outer);
    if (!f) return;
    int nparams = 0;
    for (int i = 0; i < fnn->nitems; i++) {
        Node *p = fnn->items[i];
        int slot = declare(st, f, p->name, p->span, false);
        if (slot >= 0) {
            p->sym_kind = SYM_LOCAL;
            p->sym_index = slot;
            nparams++;
        }
    }
    f->info->nparams = nparams;
    res_block(st, f, fnn->b);
    f->info->nlocals = f->next_slot;
    f->info->nupvals = f->nupv;
    if (f->nupv > 0) {
        UpvalDescInfo *u = siu_malloc(sizeof(UpvalDescInfo) * (size_t)f->nupv);
        if (u) memcpy(u, f->upv, sizeof(UpvalDescInfo) * (size_t)f->nupv);
        f->info->upvals = u;
    }
    if (f->box && f->next_slot > 0) {
        bool *b = siu_calloc(1, (size_t)f->next_slot);
        if (b) {
            for (int i = 0; i < f->next_slot && i < f->boxcap; i++) b[i] = f->box[i];
            f->info->boxed = b;
        }
    }
    fnn->fninfo = f->info;
}

static void res_expr(RSt *st, RFn *f, Node *e)
{
    if (!e) return;
    switch (e->kind) {
    case N_IDENT: {
        int bi = stdlib_builtin_index(e->name);
        if (bi >= 0) {
            e->sym_kind = SYM_BUILTIN;
            e->sym_index = bi;
            break;
        }
        LR r = rf_lookup(st, f, e->name);
        if (r.found) {
            e->sym_kind = r.kind;
            e->sym_index = r.idx;
        } else {
            e->sym_kind = SYM_LOCAL;
            e->sym_index = 0;
            Diagnostic *d = mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0301,
                                    e->span, "undefined variable '%s'", e->name);
            if (d) {
                const char *near = nearest_name(f, e->name);
                if (near) diag_help(d, "did you mean '%s'?", near);
                else diag_help(d, "declare this variable with let first");
            }
        }
        break;
    }
    case N_BINARY:
    case N_UNARY:
        res_expr(st, f, e->a);
        res_expr(st, f, e->b);
        break;
    case N_CALL:
        res_expr(st, f, e->a);
        for (int i = 0; i < e->nitems; i++) res_expr(st, f, e->items[i]);
        break;
    case N_INDEX:
        res_expr(st, f, e->a);
        res_expr(st, f, e->b);
        break;
    case N_FIELD: {
        res_expr(st, f, e->a);
        if (e->a && e->a->kind == N_IDENT && e->a->sym_kind == SYM_LOCAL) {
            ModuleUnit *tu = NULL;
            for (int i = 0; i < st->nimp; i++)
                if (st->imps[i].slot == e->a->sym_index) { tu = st->imps[i].u; break; }
            if (tu && !tu->is_builtin) {
                bool ok = false;
                for (int i = 0; i < tu->nexports; i++)
                    if (strcmp(tu->exports[i].name, e->name) == 0) { ok = true; break; }
                if (!ok) {
                    Diagnostic *d = mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0310,
                                            e->span, "module '%s' does not export '%s'",
                                            tu->name, e->name);
                    if (d) {
                        char list[256]; size_t off = 0;
                        for (int i = 0; i < tu->nexports && off < sizeof list - 8 && i < 8; i++)
                            off += (size_t)snprintf(list + off, sizeof list - off,
                                                    "%s%s", i ? " " : "",
                                                    tu->exports[i].name);
                        if (tu->nexports > 0) diag_note(d, "names this module exports: %s", list);
                    }
                }
            }
        }
        break;
    }
    case N_LIST_LIT:
    case N_MAP_LIT:
        for (int i = 0; i < e->nitems; i++) res_expr(st, f, e->items[i]);
        break;
    case N_FN_EXPR:
        res_fn_body(st, f, e);
        break;
    case N_LITERAL:
    default:
        break;
    }
}

static void res_block(RSt *st, RFn *f, Node *b)
{
    if (!b) return;
    sc_push(f);
    bool seen = false;
    for (int i = 0; i < b->nitems; i++) {
        if (seen)
            mk_diag(st->diags, SEV_WARNING, PH_RESOLVE, SIU_W0302,
                    b->items[i]->span, "this line never runs (an earlier return already exited)");
        res_stmt(st, f, b->items[i], false, &seen);
    }
    sc_pop(f);
}

static void res_stmt(RSt *st, RFn *f, Node *s, bool top, bool *seen_ret)
{
    switch (s->kind) {
    case N_LET: {
        int slot = declare(st, f, s->name, s->span, false);
        if (slot >= 0) s->sym_index = slot;
        res_expr(st, f, s->a);
        if (top && s->flag) {
            if (st->nexps < st->capexps) {
                st->exps[st->nexps].name = s->name;
                st->exps[st->nexps].slot = s->sym_index;
                st->nexps++;
            }
        }
        break;
    }
    case N_FN_DECL: {
        /* Module-level fns already reserved their slots in the first pass (forward references / mutual recursion);
         * if the name already exists in the current frame scope (hoisted), skip the duplicate declaration and resolve only the body. */
        if (!fn_find(f, s->name)) {
            int slot = declare(st, f, s->name, s->span, false);
            if (slot >= 0) s->sym_index = slot;
        } else {
            /* hoisted: take back the reserved slot index */
            Slot *ex = fn_find(f, s->name);
            s->sym_index = ex->slot;
        }
        res_fn_body(st, f, s);
        if (top && s->flag) {
            if (st->nexps < st->capexps) {
                st->exps[st->nexps].name = s->name;
                st->exps[st->nexps].slot = s->sym_index;
                st->nexps++;
            }
        }
        break;
    }
    case N_BLOCK:
        res_block(st, f, s);
        break;
    case N_IF:
        res_expr(st, f, s->a);
        res_block(st, f, s->b);
        if (s->c) {
            if (s->c->kind == N_BLOCK) res_block(st, f, s->c);
            else { bool sub = false; res_stmt(st, f, s->c, false, &sub); }
        }
        break;
    case N_WHILE:
        st->loop_depth++;
        res_expr(st, f, s->a);
        res_block(st, f, s->b);
        st->loop_depth--;
        break;
    case N_FOR: {
        st->loop_depth++;
        sc_push(f);
        int slot = declare(st, f, s->name, s->span, false);
        if (slot >= 0) s->sym_index = slot;
        res_expr(st, f, s->a);
        res_block(st, f, s->b);
        sc_pop(f);
        st->loop_depth--;
        break;
    }
    case N_RETURN:
        if (f == st->mod_frame)
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0305, s->span,
                    "'return' is only allowed inside a function");
        res_expr(st, f, s->a);
        *seen_ret = true;
        break;
    case N_BREAK:
        if (st->loop_depth == 0)
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0303, s->span,
                    "'break' is only allowed inside a loop");
        break;
    case N_CONTINUE:
        if (st->loop_depth == 0)
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0304, s->span,
                    "'continue' is only allowed inside a loop");
        break;
    case N_IMPORT: {
        if (!is_ident_name(s->name)) {
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0306, s->span,
                    "the introduced name '%s' is not a valid identifier", s->name);
            break;
        }
        int slot = declare(st, f, s->name, s->span, true);
        if (slot < 0) break;
        s->sym_index = slot;
        ModuleUnit *tu = NULL;
        if (s->flag) {
            const char *mn = (s->a && s->a->kind == N_LITERAL && s->a->lit.type == V_STR)
                                 ? s->a->lit.as.s->data : s->name;
            tu = mg_find_builtin(st->g, mn);
        } else if (s->a && s->a->kind == N_LITERAL && s->a->lit.type == V_STR) {
            char *resolved = join_normalize(st->mod->dir, s->a->lit.as.s->data);
            if (resolved) { tu = mg_find_by_path(st->g, resolved); siu_free(resolved); }
        }
        if (tu && st->nimp < st->capimp) {
            st->imps[st->nimp].slot = slot;
            st->imps[st->nimp].u = tu;
            st->nimp++;
        }
        /* Rewrite the import literal to the normalized real path.
         * At runtime OP_IMPORT matches this string against the module table md->path by "whole-string equality / suffix equality";
         * a relative spelling containing ".." (such as "../../lib.siu") is never a suffix of a normalized path,
         * so without the rewrite the failure shows up at runtime (not at parse time) as "cannot find module". Whole-string equality then hits the cache. */
        if (tu && !tu->is_builtin && s->a && s->a->kind == N_LITERAL &&
            s->a->lit.type == V_STR) {
            Value nv = v_str(tu->path);
            if (nv.type == V_STR && nv.as.s) s->a->lit = nv;
        }
        break;
    }
    case N_EXPORT:
        if (!top) {
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0311, s->span,
                    "export is only allowed at module top level");
            break;
        }
        if (!s->a || (s->a->kind != N_FN_DECL && s->a->kind != N_LET)) {
            mk_diag(st->diags, SEV_ERROR, PH_RESOLVE, SIU_E0308, s->span,
                    "export only applies to fn or let declarations");
            break;
        }
        s->a->flag = true;
        {
            bool sub = false;
            res_stmt(st, f, s->a, true, &sub);
        }
        break;
    case N_EXPR_STMT:
        res_expr(st, f, s->a);
        break;
    case N_ASSIGN:
        res_expr(st, f, s->a);
        res_expr(st, f, s->b);
        break;
    default:
        break;
    }
}

static void resolve_module(ModuleGraph *g, ModuleUnit *u, DiagList *dl)
{
    RSt st;
    memset(&st, 0, sizeof st);
    st.diags = dl;
    st.g = g;
    st.mod = u;
    st.capimp = 16;
    st.imps = siu_calloc(1, sizeof(ImpBind) * (size_t)st.capimp);
    st.capexps = 16;
    st.exps = siu_calloc(1, sizeof(ExportRec) * (size_t)st.capexps);

    RFn *mod = fn_push(&st, NULL);
    if (!mod) goto cleanup;
    st.mod_frame = mod;
    /* First pass: reserve slots for every module-level fn (without resolving the body),
     * so later declarations and mutually recursive names are already visible while the second pass resolves bodies.
     * Block-level lets are still declared in order (an assignment target must come before its use). */
    for (int i = 0; i < u->ast->nitems; i++) {
        Node *it = u->ast->items[i];
        if (it->kind == N_FN_DECL) {
            int slot = declare(&st, mod, it->name, it->span, false);
            if (slot >= 0) it->sym_index = slot;
        }
    }
    {
        bool seen = false;
        for (int i = 0; i < u->ast->nitems; i++)
            res_stmt(&st, mod, u->ast->items[i], true, &seen);
    }

    mod->info->nparams = 0;
    mod->info->nlocals = mod->next_slot;
    mod->info->nupvals = mod->nupv;
    if (mod->nupv > 0) {
        UpvalDescInfo *uv = siu_malloc(sizeof(UpvalDescInfo) * (size_t)mod->nupv);
        if (uv) memcpy(uv, mod->upv, sizeof(UpvalDescInfo) * (size_t)mod->nupv);
        mod->info->upvals = uv;
    }
    if (mod->box && mod->next_slot > 0) {
        bool *b = siu_calloc(1, (size_t)mod->next_slot);
        if (b) {
            for (int i = 0; i < mod->next_slot && i < mod->boxcap; i++) b[i] = mod->box[i];
            mod->info->boxed = b;
        }
    }
    u->ast->fninfo = mod->info;

    for (int i = 0; i < st.nused; i++) {
        UsedRec *ur = &st.used[i];
        /* The scope may already be popped and reused by a later sc_push (s set to NULL/freed),
         * in which case this record is stale; an unused-variable warning for a block is moot once the block is gone. */
        if (ur->sc < 0 || ur->sc >= ur->f->nsc) continue;
        Scope *sc = &ur->f->sc[ur->sc];
        if (!sc->s || ur->idx < 0 || ur->idx >= sc->n) continue;
        /* Re-address through the current pointer: Scope.s[] may have been reallocated to a new address long ago. */
        Slot *sl = &sc->s[ur->idx];
        if (sl->read) continue;
        if (sl->name[0] == '_') continue;
        bool exported = false;
        for (int e = 0; e < st.nexps; e++)
            if (st.exps[e].slot == sl->slot) { exported = true; break; }
        if (exported) continue; /* exported names are used from the outside, so they do not count as unused */
        mk_diag(dl, SEV_WARNING, PH_RESOLVE, SIU_W0301, sl->decl,
                "variable '%s' is never used after it is declared", sl->name);
    }

    if (st.nexps > 0) {
        ExportRec *ex = siu_malloc(sizeof(ExportRec) * (size_t)st.nexps);
        if (ex) {
            memcpy(ex, st.exps, sizeof(ExportRec) * (size_t)st.nexps);
            u->ast->exports = ex;
            u->ast->nexports = st.nexps;
            u->exports = ex;
            u->nexports = st.nexps;
        }
    }

cleanup:
    for (int i = 0; i < st.ntrk; i++) {
        RFn *f = st.trk[i];
        if (f->sc) {
            /* Free only scopes still live (k<nsc); popped slots are recycled by sc_push,
             * and the small number of never-reused ones leaks as before (do not walk capsc - new realloc slots are uninitialized). */
            for (int k = 0; k < f->nsc; k++) {
                siu_free(f->sc[k].s);
                siu_free(f->sc[k].h);
            }
            siu_free(f->sc);
        }
        siu_free(f->upv);
        siu_free(f->box);
        siu_free(f);
    }
    siu_free(st.trk);
    siu_free(st.used);
    siu_free(st.imps);
    siu_free(st.exps);
}

/* ================= entry ================= */

ModuleGraph *resolver_build_graph(const char *entry_path, DiagList *diags,
                                  SourceSet *sources)
{
    ModuleGraph *g = siu_calloc(1, sizeof(ModuleGraph));
    if (!g) { oom_note(diags); return NULL; }
    g->diags = diags;
    g->sources = sources;
    g->pool = sp_new();
    if (!g->pool) { siu_free(g); oom_note(diags); return NULL; }

    size_t src_len = 0;
    unsigned char *raw = read_whole(entry_path, &src_len, diags);
    if (!raw) { module_graph_free(g); return NULL; }

    size_t bom = 0;
    if (src_len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) bom = 3;
    size_t bad = utf8_validate(raw + bom, src_len - bom);
    if (bad != 0) {
        mk_diag(diags, SEV_ERROR, PH_LEX, SIU_E0106, span_none(),
                "the source file is not valid UTF-8 (byte %zu)", bad + bom + 1);
        siu_free(raw);
        module_graph_free(g);
        return NULL;
    }

    char *edir = NULL, *ebase = NULL;
    split_dir_base(entry_path, &edir, &ebase);
    siu_free(ebase);

    ModuleUnit *entry = mg_push(g, entry_path, edir, "main", true);
    siu_free(edir);
    if (!entry) { siu_free(raw); module_graph_free(g); return NULL; }

    const char *fpath = ss_add(sources, entry_path, (const char *)raw + bom, src_len - bom);
    if (!fpath) {
        dl_add(diags, SEV_ERROR, PH_INTERNAL, SIU_E9000, "failed to register the source");
        siu_free(raw);
        module_graph_free(g);
        return NULL;
    }

    entry->source = siu_strndup((const char *)raw + bom, src_len - bom);
    entry->source_len = src_len - bom;
    siu_free(raw);
    if (!entry->source) { oom_note(diags); module_graph_free(g); return NULL; }

    entry->arena = ast_arena_new();
    if (!entry->arena) { oom_note(diags); module_graph_free(g); return NULL; }
    entry->ast = parse_program(entry->arena, fpath, entry->source, entry->source_len,
                               diags, sources, g->pool);

    entry->state = 1;
    g->loadcap = 8;
    g->loadstack = siu_malloc(sizeof(ModuleUnit *) * (size_t)g->loadcap);
    if (!g->loadstack) { oom_note(diags); module_graph_free(g); return NULL; }
    g->loadstack[g->loaddepth++] = entry;
    load_imports_of(g, entry, diags);
    g->loaddepth--;
    entry->state = 2;

    if (dl_error_count(diags) > 0) return g;

    /* dependencies first: modules are appended after their parent as the DFS loads them, so reverse order is post-order,
     * which guarantees the exports of imported modules are built before the entry resolves mx.greet. */
    for (int i = (int)g->count - 1; i >= 0; i--) {
        ModuleUnit *u = g->units[i];
        if (u->is_builtin || !u->ast) continue;
        resolve_module(g, u, diags);
    }
    return g;
}

void module_graph_free(ModuleGraph *g)
{
    if (!g) return;
    for (int i = 0; i < g->count; i++) module_graph_free_unit(g->units[i]);
    siu_free(g->units);
    siu_free(g->loadstack);
    sp_free(g->pool);
    siu_free(g);
}

size_t mg_count(const ModuleGraph *g) { return g ? (size_t)g->count : 0; }

ModuleUnit *mg_at(const ModuleGraph *g, size_t index)
{
    if (!g || index >= (size_t)g->count) return NULL;
    return g->units[index];
}

ModuleUnit *mg_entry(const ModuleGraph *g)
{
    if (!g) return NULL;
    for (int i = 0; i < g->count; i++)
        if (g->units[i]->is_entry) return g->units[i];
    return NULL;
}

ModuleUnit *mg_find_by_path(const ModuleGraph *g, const char *path)
{
    if (!g || !path) return NULL;
    for (int i = 0; i < g->count; i++)
        if (strcmp(g->units[i]->path, path) == 0) return g->units[i];
    return NULL;
}

ModuleUnit *mg_find_builtin(const ModuleGraph *g, const char *name)
{
    if (!g || !name) return NULL;
    for (int i = 0; i < g->count; i++)
        if (g->units[i]->is_builtin && strcmp(g->units[i]->name, name) == 0)
            return g->units[i];
    return NULL;
}
