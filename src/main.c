/* Siu command-line entry point (docs/01 §5, docs/03 §6)
 * Parses arguments, dispatches subcommands and enforces exit codes plus stdout/stderr discipline only; it holds no language semantics.
 */
#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#include <strings.h>   /* strcasecmp */
#include <errno.h>
#include <sys/stat.h>  /* mkdir */
#include <sys/types.h>
#endif

#include "siu/version.h"
#include "siu/tokens.h"
#include "common.h"
#include "status.h"
#include "value.h"
#include "diag.h"
#include "errors.h"
#include "stdlib.h"
#include "compiler.h"
#include "bytecode.h"
#include "vm.h"
#include "json_internal.h"
#include "pe.h"
#include "nativegen.h"
#ifdef _WIN32
#else
#include "elf_pack.h"
#endif

#define EXIT_OK        0
#define EXIT_USAGE    64
#define EXIT_COMPILE  65
#define EXIT_INPUT    66
#define EXIT_RUNTIME  70
#define EXIT_IO       74

#ifdef _WIN32
#define siu_stricmp _stricmp
#define SIU_PATH_BUF MAX_PATH
#define SIU_SEP '\\'
#else
#define siu_stricmp strcasecmp
#define SIU_PATH_BUF 4096
#define SIU_SEP '/'
#endif

/* Camera-ready suffix test used by the CLI to tell a source file from a bytecode image. */
static bool has_suffix_ci(const char *s, const char *suffix) {
    size_t ls, lf;
    if (s == NULL || suffix == NULL) return false;
    ls = strlen(s);
    lf = strlen(suffix);
    if (ls < lf) return false;
    return siu_stricmp(s + ls - lf, suffix) == 0;
}

/* Create one directory and every parent it needs; succeeds when the directory already exists. */
static bool ensure_dir(const char *path) {
#ifdef _WIN32
    char buf[MAX_PATH];
    size_t i, len;
    if (path == NULL || strlen(path) >= MAX_PATH) return false;
    snprintf(buf, sizeof buf, "%s", path);
    len = strlen(buf);
    for (i = 1; i <= len; i++) {
        if (buf[i] == '\\' || buf[i] == '/' || buf[i] == '\0') {
            char saved = buf[i];
            buf[i] = '\0';
            if (!CreateDirectoryA(buf, NULL)) {
                DWORD e = GetLastError();
                if (e != ERROR_ALREADY_EXISTS) {
                    DWORD attr = GetFileAttributesA(buf);
                    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                        buf[i] = saved;
                        return false;
                    }
                }
            }
            buf[i] = saved;
        }
    }
    return true;
#else
    char buf[4096];
    size_t i, len;
    if (path == NULL || strlen(path) >= sizeof buf) return false;
    snprintf(buf, sizeof buf, "%s", path);
    len = strlen(buf);
    for (i = 1; i <= len; i++) {
        if (buf[i] == '/' || buf[i] == '\0') {
            char saved = buf[i];
            buf[i] = '\0';
            if (mkdir(buf, 0777) != 0 && errno != EEXIST) {
                buf[i] = saved;
                return false;
            }
            buf[i] = saved;
        }
    }
    return true;
#endif
}

typedef struct Opts {
    bool        json;
    bool        no_warn;
    bool        quiet;
    bool        trace;
    bool        verify;
    int         max_errors;
    const char *color;          /* "auto"/"always"/"never" */
    const char *source_root;
    int64_t     max_steps;
    const char *bc_path;
    const char *out_path;
    const char *emit;           /* "exe" | "siuc" | "both" */
} Opts;

static void opts_init(Opts *o) {
    o->json = false;
    o->no_warn = false;
    o->quiet = false;
    o->trace = false;
    o->verify = false;
    o->max_errors = SIU_DEFAULT_MAX_ERRORS;
    o->color = "auto";
    o->source_root = NULL;
    o->max_steps = 0;
    o->bc_path = NULL;
    o->out_path = NULL;
    /* The default product is a bytecode image: `siu a.siu -o dist/a` writes dist/a.sgi only.
     * --pc=exe and --pc=nat are opt-in; the old "both" default is gone. */
    o->emit = "siuc";
}

static void setup_console(void) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    /* All three std handles are binary: no CRLF<->LF translation and no 0x1A (Ctrl+Z) treated as EOF.
     * Siu decides line endings itself (println writes '\n'), matching binary fs reads and writes. */
    _setmode(_fileno(stdin),  _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    {
        HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
        DWORD mode = 0;
        if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
            SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
        h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode)) {
            SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
#endif
}

static bool stderr_is_tty(void) {
#ifdef _WIN32
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

static bool resolve_color(const char *mode) {
    if (mode == NULL) return false;
    if (strcmp(mode, "always") == 0) return true;
    if (strcmp(mode, "never") == 0) return false;
    /* auto */
    {
        const char *nc = getenv("NO_COLOR");
        if (nc != NULL && nc[0] != '\0') return false;
    }
    return stderr_is_tty();
}

static void fill_render_opts(RenderOpts *ro, const Opts *o, SourceSet *sources) {
    ro->color = resolve_color(o->color);
    ro->json = o->json;
    ro->no_warn = o->no_warn;
    ro->quiet = o->quiet;
    ro->trace = o->trace;
    ro->max_errors = o->max_errors;
    ro->source_root = o->source_root;
    ro->sources = sources;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "Siu 0.2.1 - a lightweight compiled language (by SuiYe_TR)\n"
        "\n"
        "Usage:\n"
        "  siu <file.siu>                      run through the VM\n"
        "  siu <file.sgi>                      run a bytecode image\n"
        "  siu <file.siu> -check               parse and check, produce nothing\n"
        "  siu <file.siu> -tokens [--json]     dump the token stream\n"
        "  siu <file.siu> -o <base> [--pc=exe|nat|elf|sgi]\n"
        "                                      compile; default sgi (bytecode image)\n"
        "  siu -stdlib [--json] [--verify]     list every library function with a signature\n"
        "  siu -repl                           interactive session; :help lists the commands\n"
        "  siu -dump <file.sgi>                decode the container and print header + payload JSON\n"
        "  siu -explain <code> | -explain --list\n"
        "                                      explain one diagnostic code\n"
        "  siu --help\n"
        "  siu --version\n"
        "\n"
        "Compile targets (--pc=):\n"
        "  sgi   bytecode image <base>.sgi, run by the VM (default)\n"
        "  exe   self-contained image with an embedded runtime, about 350 KB\n"
        "  nat   native executable, hand-written PE32+ on Windows / ELF64 on Linux\n"
        "  elf   Linux native ELF executable generated straight from the AST\n"
        "  elfvm Linux ELF executable with an embedded VM and bytecode\n"
        "\n"
        "General options:\n"
        "  --color=auto|always|never   default auto\n"
        "  --json                      diagnostics as JSONL on stderr\n"
        "  --no-warn                   hide warnings (prints how many were hidden)\n"
        "  --max-errors=N              render at most N errors, default 20\n"
        "  --source-root=DIR           locate sources when running a .sgi image\n"
        "  --max-steps=N               VM instruction step limit, 0 = unlimited\n"
        "  --trace                     print locals on a runtime error\n"
        "  --oe=0..7                   size optimisation for --pc=nat/elf, default 0\n"
        "                              0 keeps the plain emitter, 7 is the smallest image\n"
        "  -o <base>                   output base name (.sgi/.exe/.elf suffix optional)\n"
        "                              a bare name lands in dists\\<source stem>\\dist (created for you)\n");
}

static void print_usage_for(const char *cmd, FILE *out) {
    if (strcmp(cmd, "run") == 0) {
        fprintf(out, "Usage: siu <file.siu | file.sgi> [program args...]\n"
                     "Options: --json --no-warn --max-errors=N --source-root=DIR --max-steps=N --trace --color=...\n");
    } else if (strcmp(cmd, "build") == 0) {
        fprintf(out, "Usage: siu <file.siu> -o <base> [--pc=exe|nat|elf|sgi] [--oe=0..7]\n"
                     "Options: --json --no-warn --max-errors=N --color=...\n");
    } else if (strcmp(cmd, "check") == 0) {
        fprintf(out, "Usage: siu <file.siu> -check\n"
                     "Options: --json --no-warn --max-errors=N --color=...\n");
    } else if (strcmp(cmd, "tokens") == 0) {
        fprintf(out, "Usage: siu <file.siu> -tokens [--json]\n"
                     "Options: --json (the token stream is written as JSONL to stdout)\n");
    } else if (strcmp(cmd, "stdlib") == 0) {
        fprintf(out, "Usage: siu -stdlib [--json] [--verify]\n");
    } else if (strcmp(cmd, "explain") == 0) {
        fprintf(out, "Usage: siu -explain <code> | siu -explain --list\n");
    } else {
        print_usage(out);
    }
}

/* ---- CLI diagnostics ---- */

static void emit_cli_error(const char *code, const char *message, const char *help,
                           const char *usage_cmd, const Opts *o, SourceSet *sources) {
    DiagList dl;
    RenderOpts ro;
    Diagnostic *d;
    dl_init(&dl);
    d = dl_add(&dl, SEV_ERROR, PH_CLI, code, "%s", message);
    if (d != NULL) {
        if (help != NULL) diag_help(d, "%s", help);
    }
    fill_render_opts(&ro, o, sources);
    (void)diag_render_all(&dl, &ro, stderr);
    if (usage_cmd != NULL) print_usage_for(usage_cmd, stderr);
    dl_free(&dl);
}

/* ---- Argument parsing ---- */

static bool parse_positive_int(const char *text, long long *out) {
    char *end = NULL;
    long long v;
    if (text == NULL || text[0] == '\0') return false;
    v = strtoll(text, &end, 10);
    if (end == NULL || *end != '\0') return false;
    if (v < 0) return false;
    *out = v;
    return true;
}

/* Returns false on an unknown option (err_opt points at it, err_kind=0) or an invalid value (err_kind=1) */
static bool parse_common(int argc, char **argv, int *i, Opts *o, const char **err_opt, int *err_kind) {
    const char *a = argv[*i];
    (void)argc;
    if (err_kind) *err_kind = 0;
    if (strcmp(a, "--json") == 0) { o->json = true; return true; }
    if (strcmp(a, "--no-warn") == 0) { o->no_warn = true; return true; }
    if (strcmp(a, "--trace") == 0) { o->trace = true; return true; }
    if (strcmp(a, "--verify") == 0) { o->verify = true; return true; }
    if (strncmp(a, "--color=", 8) == 0) {
        const char *v = a + 8;
        if (strcmp(v, "auto") == 0 || strcmp(v, "always") == 0 || strcmp(v, "never") == 0) {
            o->color = v;
            return true;
        }
        *err_opt = a;
        if (err_kind) *err_kind = 1;
        return false;
    }
    if (strncmp(a, "--max-errors=", 13) == 0) {
        long long v = 0;
        if (!parse_positive_int(a + 13, &v) || v <= 0) { *err_opt = a; if (err_kind) *err_kind = 1; return false; }
        o->max_errors = (v > 100000 ? 100000 : (int)v);
        return true;
    }
    if (strncmp(a, "--source-root=", 14) == 0) {
        o->source_root = a + 14;
        return true;
    }
    if (strncmp(a, "--max-steps=", 12) == 0) {
        long long v = 0;
        if (!parse_positive_int(a + 12, &v)) { *err_opt = a; if (err_kind) *err_kind = 1; return false; }
        o->max_steps = (int64_t)v;
        return true;
    }
    *err_opt = a;
    return false;
}

static bool is_option(const char *a) {
    return a != NULL && a[0] == '-' && a[1] != '\0';
}

/* ---- Version / help ---- */

static int cmd_version(void) {
    printf("siu %s\n", SIU_VERSION);
    printf("Author %s\n", SIU_AUTHOR);
    printf("Compiler: %s\n", __VERSION__);
    printf("Build date: %s %s\n", __DATE__, __TIME__);
    printf("Bytecode version: %d\n", SIU_BC_VERSION);
    return EXIT_OK;
}

static int cmd_help(void) {
    print_usage(stdout);
    return EXIT_OK;
}

/* ---- explain ---- */

static const char *phase_label(const char *phase) {
    if (phase == NULL) return "unknown";
    if (strcmp(phase, "lex") == 0) return "lexer";
    if (strcmp(phase, "parse") == 0) return "parser";
    if (strcmp(phase, "resolve") == 0) return "resolver";
    if (strcmp(phase, "compile") == 0) return "compiler";
    if (strcmp(phase, "runtime") == 0) return "runtime";
    if (strcmp(phase, "io") == 0) return "I/O";
    if (strcmp(phase, "cli") == 0) return "cli";
    if (strcmp(phase, "bytecode") == 0) return "bytecode";
    if (strcmp(phase, "internal") == 0) return "internal";
    return phase;
}

/* Normalize a user-supplied error code into the canonical "SIU-E####"/"SIU-W####" form.
 * Only ASCII case folding is applied; a missing prefix gets "SIU-". No fuzzy matching. The design lives in build/explain_design.md. */
static void normalize_explain_code(const char *raw, char *out, size_t cap) {
    size_t i = 0, n = 0;
    if (cap == 0) return;
    while (raw[i] != '\0' && n + 1 < cap) {
        unsigned char c = (unsigned char)raw[i];
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
        out[n++] = (char)c;
        i++;
    }
    out[n] = '\0';
    if (n >= 4 && out[0] == 'S' && out[1] == 'I' && out[2] == 'U' && out[3] == '-') {
        return; /* already carries the SIU- prefix */
    }
    if (n + 5 <= cap) {
        memmove(out + 4, out, n + 1);
        out[0] = 'S'; out[1] = 'I'; out[2] = 'U'; out[3] = '-';
    }
    /* When the buffer is too small, keep the folded string without the prefix; the lookup then misses naturally and returns 64, which is safe */
}

static int cmd_explain(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[2], "--list") == 0) {
        size_t n = errors_count();
        size_t i;
        for (i = 0; i < n; i++) {
            const ErrorInfo *e = errors_at(i);
            printf("%-10s %-6s %s\n", e->code, phase_label(e->phase), e->title);
        }
        printf("%zu error and warning codes\n", n);
        return EXIT_OK;
    }
    if (argc < 3) {
        fprintf(stderr, "siu: explain is missing an error code (see siu explain --list for all of them)\n");
        print_usage_for("explain", stderr);
        return EXIT_USAGE;
    }
    {
        char norm[64];
        const ErrorInfo *e;
        int k;
        normalize_explain_code(argv[2], norm, sizeof(norm));
        e = errors_lookup(norm);
        if (e == NULL) {
            fprintf(stderr, "siu: no error code '%s' (see siu explain --list for all of them)\n", argv[2]);
            return EXIT_USAGE;
        }
        printf("%-10s %s  %s\n", e->code, phase_label(e->phase), e->title);
        if (e->message_template != NULL) {
                printf("Message template: %s\n", e->message_template);
        }
        if (e->ncauses > 0) {
                printf("Common situations:\n");
            for (k = 0; k < e->ncauses; k++) printf("  %d) %s\n", k + 1, e->causes[k]);
        }
        if (e->nfixes > 0) {
                printf("How to fix:\n");
            for (k = 0; k < e->nfixes; k++) printf("  - %s\n", e->fixes[k]);
        }
        if (e->nrelated > 0) {
                printf("Related: ");
            for (k = 0; k < e->nrelated; k++) {
                if (k > 0) printf(", ");
                printf("%s", e->related[k]);
            }
            printf("\n");
        }
        printf("help policy: %s\n", e->help_policy != NULL ? e->help_policy : "optional");
    }
    return EXIT_OK;
}

/* ---- stdlib list ---- */

static void json_add_params(JVal *entry, const char *sig) {
    JVal *arr = jv_arr();
    const char *lp;
    const char *rp;
    if (sig != NULL && (lp = strchr(sig, '(')) != NULL && (rp = strrchr(sig, ')')) != NULL && rp > lp) {
        const char *p = lp + 1;
        while (p < rp) {
            const char *comma = p;
            char name[128];
            size_t len;
            while (comma < rp && *comma != ',') comma++;
            while (p < comma && (*p == ' ' || *p == '\t')) p++;
            len = (size_t)(comma - p);
            while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
            if (len > 0 && len < sizeof(name)) {
                memcpy(name, p, len);
                name[len] = '\0';
                jv_arr_push(arr, jv_str(name));
            }
            p = (comma < rp) ? comma + 1 : comma;
        }
    }
    jv_obj_set(entry, "params", arr);
}

static int cmd_stdlib_list(const Opts *o, SourceSet *sources) {
    size_t n = stdlib_count();
    const NativeEntry *entries = stdlib_entries();
    size_t i;
    (void)sources;

    if (o->json || o->verify) {
        JVal *root = jv_obj();
        JVal *funcs = jv_arr();
        JVal *consts = jv_arr();
        char *text;
        if (root == NULL || funcs == NULL || consts == NULL) {
            fprintf(stderr, "siu: out of memory; cannot export the catalog\n");
            return EXIT_RUNTIME;
        }
        jv_obj_set(root, "version", jv_str(SIU_VERSION));
        jv_obj_set(root, "count", jv_int((int64_t)n));
        for (i = 0; i < n; i++) {
            const NativeEntry *e = &entries[i];
            JVal *item = jv_obj();
            if (item == NULL) break;
            jv_obj_set(item, "module", jv_str(e->module));
            jv_obj_set(item, "name", jv_str(e->name));
            json_add_params(item, e->signature);
            jv_obj_set(item, "min_args", jv_int(e->min_args));
            jv_obj_set(item, "max_args", jv_int(e->max_args));
            jv_obj_set(item, "variadic", jv_bool(e->variadic));
            jv_obj_set(item, "returns", jv_str(e->returns != NULL ? e->returns : ""));
            jv_obj_set(item, "failure", jv_str(e->failure != NULL ? e->failure : ""));
            jv_obj_set(item, "mutates", jv_bool(e->mutates));
            jv_obj_set(item, "doc_row", jv_int(e->doc_row));
            jv_arr_push(funcs, item);
        }
        jv_obj_set(root, "functions", funcs);
        jv_arr_push(consts, jv_str("math.pi"));
        jv_arr_push(consts, jv_str("math.e"));
        jv_arr_push(consts, jv_str("math.inf"));
        jv_arr_push(consts, jv_str("math.nan"));
        jv_obj_set(root, "constants", consts);
        if (o->verify) {
            printf("all-entries-have-fn: %s\n", stdlib_all_have_fn() ? "true" : "false");
        }
        text = json_internal_stringify(root, 0);
        if (text == NULL) {
            jv_free(root);
            fprintf(stderr, "siu: out of memory; cannot serialize the catalog\n");
            return EXIT_RUNTIME;
        }
        printf("%s\n", text);
        free(text);
        jv_free(root);
        return EXIT_OK;
    }

    printf("SIU stdlib v%s: %zu functions\n", SIU_VERSION, n);
    for (i = 0; i < n; i++) {
        const NativeEntry *e = &entries[i];
        printf("  [%03d] %s.%s  %s\n", e->doc_row, e->module, e->name,
               e->signature != NULL ? e->signature : "");
    }
    return EXIT_OK;
}

static int cmd_stdlib(int argc, char **argv, Opts *o, SourceSet *sources) {
    int i;
    const char *err = NULL;
    if (argc < 3 || strcmp(argv[2], "list") != 0) {
        emit_cli_error(SIU_E0704, "stdlib supports only the list subcommand", "run siu stdlib list", "stdlib", o, sources);
        return EXIT_USAGE;
    }
    for (i = 3; i < argc; i++) {
        int ekind = 0;
        if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
            char msg[256];
            if (ekind == 1) snprintf(msg, sizeof(msg), "Invalid value: '%s' (must be a positive integer or a valid enum value)", err != NULL ? err : argv[i]);
            else snprintf(msg, sizeof(msg), "Unknown option '%s'", err != NULL ? err : argv[i]);
            emit_cli_error(SIU_E0701, msg, "only --json and --verify are supported", "stdlib", o, sources);
            return EXIT_USAGE;
        }
    }
    return cmd_stdlib_list(o, sources);
}

/* ---- Compilation helpers ---- */

static Program *compile_with_report(const char *path, Opts *o, DiagList *diags,
                                    SourceSet *sources, RenderOpts *ro) {
    Program *p;
    if (o->source_root != NULL) ss_set_root(sources, o->source_root);
    p = siu_compile_entry(path, diags, sources);
    fill_render_opts(ro, o, sources);
    (void)diag_render_all(diags, ro, stderr);
    return p;
}

static bool diag_has_input_error(const DiagList *dl) {
    int i;
    for (i = 0; i < dl->len; i++) {
        if (dl->items[i].severity == SEV_ERROR &&
            strcmp(dl->items[i].code, SIU_E0601) == 0) {
            return true;
        }
    }
    return false;
}

/* ---- build ---- */

/* Read a whole file into memory (the caller siu_free's it). Returns NULL on failure. */
static unsigned char *read_file_alloc(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    rewind(f);
    if (sz < 0) { fclose(f); return NULL; }
    unsigned char *b = siu_malloc((size_t)sz + 1);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); siu_free(b);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return b;
}

/* Probe that a path is readable, then close it immediately (an earlier fopen probe leaked a handle). */
static int file_ok(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

#ifdef _WIN32
/* Copy a file byte by byte; returns 1 on success. Used to put a stray runtime image back where siu expects it. */
static int copy_bytes(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) return 0;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return 0; }
    char tmp[8192];
    size_t got;
    int ok = 1;
    while ((got = fread(tmp, 1, sizeof tmp, in)) > 0) {
        if (fwrite(tmp, 1, got, out) != got) { ok = 0; break; }
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    return ok;
}
#endif

/* Locate the runtime image runtime/siurt_image.bin. Writes into buf and returns buf; returns NULL when not found.
 * If a copy turns up somewhere else (beside siu.exe, one level up, or a sibling runtime\ folder), put it back
 * into <siu.exe dir>\runtime\ so the next build does not have to search again. */
static const char *locate_runtime_image(char *buf, size_t cap)
{
    const char *env = getenv("SIU_RUNTIME_IMAGE");
    if (env && env[0] && file_ok(env)) {
        snprintf(buf, cap, "%s", env);
        return buf;
    }
    snprintf(buf, cap, "bin%crun-time%cexepc_runtime.bin", '/', '/');
    if (file_ok(buf)) return buf;
    snprintf(buf, cap, "run-time%cexepc_runtime.bin", '/');
    if (file_ok(buf)) return buf;
    snprintf(buf, cap, "runtime%csiurt_image.bin", '/');
    if (file_ok(buf)) return buf;
#ifdef _WIN32
    char self[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, self, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        char *slash = strrchr(self, '\\');
        if (slash) {
            *(slash + 1) = '\0';
            int used = snprintf(buf, cap, "%s", self);
            if (used > 0 && (size_t)used + 32 < cap) {
                memcpy(buf + used, "run-time\\exepc_runtime.bin", 27);
                if (file_ok(buf)) return buf;
                memcpy(buf + used, "bin\\run-time\\exepc_runtime.bin", 31);
                if (file_ok(buf)) return buf;
            }
            if (used > 0 && (size_t)used + 24 < cap) {
                memcpy(buf + used, "runtime\\siurt_image.bin", 24);
                if (file_ok(buf)) return buf;
            }
            /* Where a displaced copy may still be lying around. */
            char cand[MAX_PATH * 2];
            snprintf(cand, sizeof cand, "%sexepc_runtime.bin", self);
            if (file_ok(cand)) {
                char dir[MAX_PATH * 2];
                snprintf(dir, sizeof dir, "%srun-time", self);
                CreateDirectoryA(dir, NULL);
                if (used > 0 && (size_t)used + 27 < cap) {
                    memcpy(buf + used, "run-time\\exepc_runtime.bin", 27);
                    if (copy_bytes(cand, buf)) return buf;
                }
                { size_t cl = strlen(cand); if (cl >= cap) cl = cap - 1; memcpy(buf, cand, cl); buf[cl] = 0; }
                return buf;
            }
            snprintf(cand, sizeof cand, "%ssiurt_image.bin", self);
            if (file_ok(cand)) {
                char dir[MAX_PATH * 2];
                snprintf(dir, sizeof dir, "%sruntime", self);
                CreateDirectoryA(dir, NULL);
                if (used > 0 && (size_t)used + 24 < cap &&
                    copy_bytes(cand, buf)) return buf;
                { size_t cl = strlen(cand); if (cl >= cap) cl = cap - 1; memcpy(buf, cand, cl); buf[cl] = 0; }
                return buf;
            }
            /* When the exe sits in a subdirectory such as build\, walk one level up for <parent>\runtime\...,
             * so running .\siu.exe from inside build can still build native programs. */
            {
                char up[MAX_PATH];
                snprintf(up, sizeof up, "%s", self);
                size_t l = strlen(up);
                if (l && up[l - 1] == '\\') up[l - 1] = '\0';
                char *s2 = strrchr(up, '\\');
                if (s2 && s2 > up) {
                    *(s2 + 1) = '\0';
                    {
                        int ul = (int)strlen(up);
                        if (ul > 0 && (size_t)ul + 31 < cap) {
                            memcpy(buf, up, ul);
                            memcpy(buf + ul, "bin\\run-time\\exepc_runtime.bin", 31);
                            if (file_ok(buf)) return buf;
                        }
                    }
                    int used2 = snprintf(buf, cap, "%sruntime\\siurt_image.bin", up);
                    if (used2 > 0 && (size_t)used2 < cap && file_ok(buf)) return buf;
                    /* A copy dropped straight into the parent folder. */
                    snprintf(cand, sizeof cand, "%ssiurt_image.bin", up);
                    if (file_ok(cand)) {
                        char dir[MAX_PATH * 2];
                        snprintf(dir, sizeof dir, "%sruntime", self);
                        CreateDirectoryA(dir, NULL);
                        if (!copy_bytes(cand, buf)) { size_t cl = strlen(cand); if (cl >= cap) cl = cap - 1; memcpy(buf, cand, cl); buf[cl] = 0; }
                        return buf;
                    }
                }
            }
        }
    }
#endif
    return NULL;
}

#ifndef _WIN32
static bool join_path(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t bl = strlen(base), sl = strlen(suffix);
    if (bl + sl + 1 > cap) return false;
    memcpy(out, base, bl);
    memcpy(out + bl, suffix, sl + 1);
    return true;
}

/* Find the runtime ELF used by --pc=elf. It normally sits beside bin/siu. */
static const char *locate_runtime_elf(char *buf, size_t cap)
{
    const char *env = getenv("SIU_RUNTIME_ELF");
    if (env && env[0] && file_ok(env)) {
        snprintf(buf, cap, "%s", env);
        return buf;
    }
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            *slash = '\0';
            if (join_path(buf, cap, self, "/siu-rt") && file_ok(buf)) return buf;
            if (join_path(buf, cap, self, "/../bin/siu-rt") && file_ok(buf)) return buf;
        }
    }
    snprintf(buf, cap, "%s", "bin/siu-rt");
    if (file_ok(buf)) return buf;
    snprintf(buf, cap, "%s", "siu-rt");
    if (file_ok(buf)) return buf;
    return NULL;
}
#endif

/* Collect the source files used by the Program and pack them into a source-package blob (the caller siu_free's it). */
static unsigned char *collect_source_package(const Program *prog, SourceSet *sources,
                                             size_t *out_len)
{
    char **paths = NULL;
    char **texts = NULL;
    size_t *lens = NULL;
    size_t n = 0, cap = 0;
    unsigned char *pkg = NULL;

    for (int pass = 0; pass < 2; pass++) {
        int count = (pass == 0) ? prog->nspans : prog->nmodules;
        for (int k = 0; k < count; k++) {
            const char *f = (pass == 0) ? prog->spans[k].file : prog->modules[k].path;
            if (!f || !f[0]) continue;
            bool seen = false;
            for (size_t j = 0; j < n; j++) {
                if (strcmp(paths[j], f) == 0) { seen = true; break; }
            }
            if (seen) continue;
            const char *txt = ss_text(sources, f);
            if (!txt) continue;
            if (n == cap) {
                size_t ncap = cap ? cap * 2 : 8;
                char **np = siu_realloc(paths, ncap * sizeof(char *));
                char **nt = siu_realloc(texts, ncap * sizeof(char *));
                size_t *nl = siu_realloc(lens, ncap * sizeof(size_t));
                if (!np || !nt || !nl) goto done;
                paths = np; texts = nt; lens = nl;
                cap = ncap;
            }
            paths[n] = (char *)f;
            texts[n] = (char *)txt;
            lens[n] = strlen(txt);
            n++;
        }
    }
    pkg = pe_pack_sources(paths, texts, lens, n, out_len);
done:
    siu_free(paths);
    siu_free(texts);
    siu_free(lens);
    return pkg;
}

static int cmd_build(int argc, char **argv, Opts *o, SourceSet *sources) {
    const char *file = NULL;
    int i;
    const char *err = NULL;
    char base[1024];
    char stem[256];
    char out_dir[1024];
    char siuc_path[1100];
    char exe_path[1100];
    char elf_path[1100];
    char tmp_siuc[1120];
    DiagList diags;
    RenderOpts ro;
    Program *prog;
    bool want_siuc, want_exe, want_elf;

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strncmp(a, "--emit=", 7) == 0) {
            const char *v = a + 7;
            /* sgi/nat are the CLI spellings; siuc/native are the historical names, both accepted. */
            if (strcmp(v, "exe") == 0 || strcmp(v, "both") == 0) {
                o->emit = v;
                continue;
            }
            if (strcmp(v, "siuc") == 0 || strcmp(v, "sgi") == 0) {
                o->emit = "siuc";
                continue;
            }
            if (strcmp(v, "native") == 0 || strcmp(v, "nat") == 0) {
                o->emit = "native";
                continue;
            }
            if (strcmp(v, "elf") == 0) {
                o->emit = "elf";
                continue;
            }
            if (strcmp(v, "elfvm") == 0) {
                o->emit = "elf";
                continue;
            }
            emit_cli_error(SIU_E0701, "build --emit accepts only sgi|exe|nat|elf|both",
                           "write siu a.siu -o dist/a --pc=sgi", "build", o, sources);
            return EXIT_USAGE;
        }
        if (strncmp(a, "--oe", 4) == 0 && (a[4] == '=' || a[4] == '\0')) {
            const char *v = a[4] == '=' ? a + 5 : "7";
            int lvl = -1;
            if (v[0] >= '0' && v[0] <= '7' && v[1] == '\0') lvl = v[0] - '0';
            if (lvl < 0) {
                char msg[128];
                snprintf(msg, sizeof(msg), "Invalid size optimisation level '%s'", v);
                emit_cli_error(SIU_E0701, msg, "use --oe=0 .. --oe=7 (0 leaves the emitter alone)",
                               "build", o, sources);
                return EXIT_USAGE;
            }
            siu_native_set_oe(lvl);
            continue;
        }
        if (strcmp(a, "--json") == 0 || strcmp(a, "--no-warn") == 0 ||
            strcmp(a, "--trace") == 0 || strncmp(a, "--color=", 8) == 0 ||
            strncmp(a, "--max-errors=", 13) == 0 || strncmp(a, "--source-root=", 14) == 0) {
            int ekind = 0;
            if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
                char msg[256];
                if (ekind == 1) snprintf(msg, sizeof(msg), "Invalid value: '%s' (must be a positive integer or a valid enum value)", err ? err : a);
                else snprintf(msg, sizeof(msg), "Unknown option '%s'", err ? err : a);
                emit_cli_error(SIU_E0701, msg, "build supports --emit=exe|siuc|both|native|elf -o", "build", o, sources);
                return EXIT_USAGE;
            }
            continue;
        }
        if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                emit_cli_error(SIU_E0702, "build is missing the 'output base name' argument", "write siu build a.siu -o dist/a", "build", o, sources);
                return EXIT_USAGE;
            }
            o->out_path = argv[++i];
            continue;
        }
        if (is_option(a)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Unknown option '%s'", a);
            emit_cli_error(SIU_E0701, msg, "build supports --emit=exe|siuc|both|native|elf -o <base>", "build", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "build accepts exactly one input file", "use -o to name the output base", "build", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "build is missing the 'source file' argument", "write siu build hello.siu", "build", o, sources);
        return EXIT_USAGE;
    }

    /* Compute the output base name and directory.
       Default layout: dists<SEP><stem><SEP>dist<SEP><stem>.{sgi,exe}, so a successful build never
       drops files loose next to the source (or wherever the shell happened to be).
       -o with a path separator keeps that explicit path; -o with a bare name lands in dists/<stem>/dist. */
    {
        const char *p = file;
        const char *q;
        size_t len;
        for (q = file; *q; q++) if (*q == '/' || *q == '\\') p = q + 1;
        len = strlen(p);
        if (len > 4 && siu_stricmp(p + len - 4, ".siu") == 0) len -= 4;
        if (len >= 256) len = 255;
        memcpy(stem, p, len);
        stem[len] = '\0';
    }

    if (o->out_path != NULL) {
        size_t len = strlen(o->out_path);
        if (len >= sizeof(base) - 1) len = sizeof(base) - 2;
        memcpy(base, o->out_path, len);
        base[len] = '\0';
        size_t blen = strlen(base);
        if (blen > 4 && siu_stricmp(base + blen - 4, ".sgi") == 0) base[blen - 4] = '\0';
        else if (blen > 5 && siu_stricmp(base + blen - 5, ".siuc") == 0) base[blen - 5] = '\0';
        else if (blen > 4 && siu_stricmp(base + blen - 4, ".exe") == 0) base[blen - 4] = '\0';
        else if (blen > 4 && siu_stricmp(base + blen - 4, ".elf") == 0) base[blen - 4] = '\0';
        if (strchr(base, '/') == NULL && strchr(base, '\\') == NULL) {
            snprintf(out_dir, sizeof(out_dir), "dists%c%s%cdist", SIU_SEP, stem, SIU_SEP);
        } else {
            out_dir[0] = '\0';
        }
    } else {
        snprintf(out_dir, sizeof(out_dir), "dists%c%s%cdist", SIU_SEP, stem, SIU_SEP);
        snprintf(base, sizeof(base), "%s", stem);
    }

    if (out_dir[0] != '\0' && !ensure_dir(out_dir)) {
        fprintf(stderr, "siu: cannot create the output directory '%s'\n", out_dir);
        return EXIT_IO;
    }

    if (out_dir[0] != '\0') {
        snprintf(siuc_path, sizeof(siuc_path), "%s%c%s.sgi", out_dir, SIU_SEP, base);
        snprintf(exe_path, sizeof(exe_path), "%s%c%s.exe", out_dir, SIU_SEP, base);
        snprintf(elf_path, sizeof(elf_path), "%s%c%s.elf", out_dir, SIU_SEP, base);
        snprintf(tmp_siuc, sizeof(tmp_siuc), "%s%c%s.wsgi.tmp", out_dir, SIU_SEP, base);
    } else {
        snprintf(siuc_path, sizeof(siuc_path), "%s.sgi", base);
        snprintf(exe_path, sizeof(exe_path), "%s.exe", base);
        snprintf(elf_path, sizeof(elf_path), "%s.elf", base);
        snprintf(tmp_siuc, sizeof(tmp_siuc), "%s.wsgi.tmp", base);
    }

    want_siuc = (strcmp(o->emit, "siuc") == 0 || strcmp(o->emit, "both") == 0);
    want_exe = (strcmp(o->emit, "exe") == 0 || strcmp(o->emit, "both") == 0);
    want_elf = (strcmp(o->emit, "elf") == 0);

    /* --emit=native: Siu AST -> x64 machine code -> hand-written PE (no interpreter image
     * and no .siud section). A separate entry point that leaves exe/siuc/both semantics untouched.
     * Windows only: nativegen.c produces PE32+; on POSIX it falls back to a normal siuc build. */
#ifdef _WIN32
    if (strcmp(o->emit, "native") == 0) {
        DiagList nd;
        RenderOpts rn;
        dl_init(&nd);
        if (o->source_root != NULL) ss_set_root(sources, o->source_root);
        bool ok = siu_native_build(file, &nd, exe_path, sources);
        fill_render_opts(&rn, o, sources);
        (void)diag_render_all(&nd, &rn, stderr);
        if (dl_error_count(&nd) > 0) {
            dl_free(&nd);
            return EXIT_COMPILE;
        }
        dl_free(&nd);
        if (!ok) {
            fprintf(stderr, "siu: failed to generate the native exe: %s\n", exe_path);
            return EXIT_IO;
        }
        {
            FILE *f = fopen(exe_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: wrote native EXE %s (%ld bytes)\n", exe_path, sz);
        }
        return EXIT_OK;
    }
#else
    if (strcmp(o->emit, "native") == 0) {
        DiagList nd;
        RenderOpts rn;
        dl_init(&nd);
        if (o->source_root != NULL) ss_set_root(sources, o->source_root);
        bool ok = siu_native_build(file, &nd, elf_path, sources);
        fill_render_opts(&rn, o, sources);
        (void)diag_render_all(&nd, &rn, stderr);
        if (dl_error_count(&nd) > 0) {
            dl_free(&nd);
            return EXIT_COMPILE;
        }
        dl_free(&nd);
        if (!ok) {
            fprintf(stderr, "siu: failed to generate the native ELF: %s\n", elf_path);
            return EXIT_IO;
        }
        {
            FILE *f = fopen(elf_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: wrote native ELF %s (%ld bytes)\n", elf_path, sz);
        }
        return EXIT_OK;
    }
#endif

    dl_init(&diags);
    prog = compile_with_report(file, o, &diags, sources, &ro);
    if (prog == NULL) {
        if (diag_has_input_error(&diags)) {
            if (!o->json) fprintf(stderr, "siu: cannot read the input file: %s\n", file);
            dl_free(&diags);
            return EXIT_INPUT;
        }
        if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    if (dl_error_count(&diags) > 0) {
        program_free(prog);
        if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    /* Compilation succeeded; any later product failure cleans up the temporary files first, leaving nothing half-written. */

    /* 1) Write the .siuc to a temporary file first */
    {
        WriteInfo wi;
        char errbuf[256];
        wi.entry_path = file;
        wi.source_root = o->source_root;
        errbuf[0] = '\0';
        if (!program_write_siuc(prog, tmp_siuc, &wi, errbuf, sizeof(errbuf))) {
            fprintf(stderr, "siu: failed to write the bytecode: %s\n", errbuf);
            program_free(prog);
            dl_free(&diags);
            return EXIT_IO;
        }
    }

    int rc = EXIT_OK;
    unsigned char *siuc_mem = NULL;
    size_t siuc_len = 0;
    unsigned char *srcpkg = NULL;
    size_t srcpkg_len = 0;

    if (want_exe) {
        char imgbuf[SIU_PATH_BUF];
        char perr[256];
        siuc_mem = read_file_alloc(tmp_siuc, &siuc_len);
        if (!siuc_mem) {
            fprintf(stderr, "siu: cannot read the temporary bytecode\n");
            rc = EXIT_IO; goto publish;
        }
        srcpkg = collect_source_package(prog, sources, &srcpkg_len);
        if (!locate_runtime_image(imgbuf, sizeof(imgbuf))) {
            fprintf(stderr,
                    "siu: cannot find the runtime image bin%crun-time%cexepc_runtime.bin\n"
                    "     --pc=exe needs it; put it at bin%crun-time%cexepc_runtime.bin\n"
                    "     downloads: the runtime image has its own entry on the Siu site\n"
                    "     or set the environment variable SIU_RUNTIME_IMAGE to point at a copy\n", '/', '/', '/', '/');
            rc = EXIT_IO; goto publish;
        }
        perr[0] = '\0';
        if (!pe_build_exe(imgbuf, siuc_mem, siuc_len, srcpkg, srcpkg_len,
                          exe_path, perr, sizeof(perr))) {
            fprintf(stderr, "siu: failed to generate the exe: %s\n", perr);
            rc = EXIT_IO; goto publish;
        }
    }

#ifndef _WIN32
    if (want_elf) {
        char rtbuf[SIU_PATH_BUF];
        char perr[256];
        siuc_mem = read_file_alloc(tmp_siuc, &siuc_len);
        if (!siuc_mem) {
            fprintf(stderr, "siu: cannot read the temporary bytecode\n");
            rc = EXIT_IO; goto publish;
        }
        srcpkg = collect_source_package(prog, sources, &srcpkg_len);
        if (!locate_runtime_elf(rtbuf, sizeof(rtbuf))) {
            fprintf(stderr,
                    "siu: cannot find the ELF runtime 'siu-rt'\n"
                    "     --pc=elf needs it beside siu, in bin/, or at SIU_RUNTIME_ELF\n");
            rc = EXIT_IO; goto publish;
        }
        perr[0] = '\0';
        if (!elf_pack(rtbuf, siuc_mem, siuc_len, srcpkg, srcpkg_len,
                      elf_path, perr, sizeof(perr))) {
            fprintf(stderr, "siu: failed to generate the ELF: %s\n", perr);
            rc = EXIT_IO; goto publish;
        }
    }
#else
    if (want_elf) {
        fprintf(stderr, "siu: --pc=elf is supported on Linux only\n");
        rc = EXIT_USAGE; goto publish;
    }
#endif

publish:
    if (rc == EXIT_OK && want_siuc) {
        remove(siuc_path);
        if (rename(tmp_siuc, siuc_path) != 0) {
            fprintf(stderr, "siu: failed to publish '%s'\n", siuc_path);
            remove(tmp_siuc);
            rc = EXIT_IO;
        }
    } else {
        remove(tmp_siuc);
    }

    if (rc == EXIT_OK) {
        if (want_siuc) {
            FILE *f = fopen(siuc_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: wrote bytecode %s (%ld bytes)\n", siuc_path, sz);
        }
        if (want_exe) {
            FILE *f = fopen(exe_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: wrote native EXE %s (%ld bytes)\n", exe_path, sz);
        }
        if (want_elf) {
            FILE *f = fopen(elf_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: wrote ELF %s (%ld bytes)\n", elf_path, sz);
        }
    }
    siu_free(siuc_mem);
    siu_free(srcpkg);
    program_free(prog);
    dl_free(&diags);
    return rc;
}

/* ---- check ---- */

static int cmd_check(int argc, char **argv, Opts *o, SourceSet *sources) {
    const char *file = NULL;
    int i;
    const char *err = NULL;
    DiagList diags;
    RenderOpts ro;
    Program *prog;

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--json") == 0 || strcmp(a, "--no-warn") == 0 ||
            strcmp(a, "--trace") == 0 || strncmp(a, "--color=", 8) == 0 ||
            strncmp(a, "--max-errors=", 13) == 0 || strncmp(a, "--source-root=", 14) == 0) {
            int ekind = 0;
            if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
                char msg[256];
                if (ekind == 1) snprintf(msg, sizeof(msg), "Invalid value: '%s' (must be a positive integer or a valid enum value)", err ? err : a);
                else snprintf(msg, sizeof(msg), "Unknown option '%s'", err ? err : a);
                emit_cli_error(SIU_E0701, msg, "check supports --json --no-warn --max-errors=N", "check", o, sources);
                return EXIT_USAGE;
            }
            continue;
        }
        if (is_option(a)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Unknown option '%s'", a);
            emit_cli_error(SIU_E0701, msg, "check accepts exactly one source file", "check", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "check accepts exactly one input file", "write siu check hello.siu", "check", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "check is missing the 'source file' argument", "write siu check hello.siu", "check", o, sources);
        return EXIT_USAGE;
    }

    dl_init(&diags);
    prog = compile_with_report(file, o, &diags, sources, &ro);
    if (prog == NULL) {
        if (diag_has_input_error(&diags)) {
            dl_free(&diags);
            return EXIT_INPUT;
        }
        if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    program_free(prog);
    if (dl_error_count(&diags) > 0) {
        if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    if (!o->json) fprintf(stderr, "siu: check passed: %s (%d errors, %d warnings)\n", file,
            dl_error_count(&diags), dl_warning_count(&diags));
    dl_free(&diags);
    return EXIT_OK;
}

/* ---- run ---- */

static void report_runtime_error(const Diagnostic *d, Opts *o, SourceSet *sources) {
    RenderOpts ro;
    fill_render_opts(&ro, o, sources);
    if (d != NULL) diag_render_one(d, &ro, stderr);
    if (!o->json) fprintf(stderr, "siu: run failed (exit code %d)\n", EXIT_RUNTIME);
}

static int cmd_run(int argc, char **argv, Opts *o, SourceSet *sources) {
    const char *file = NULL;
    const char **prog_argv = NULL;
    int prog_argc = 0;
    int i;
    const char *err = NULL;
    bool saw_dashdash = false;
#ifdef SIU_ENABLE_TEST_HOOKS
    bool internal_fault = false;
#endif

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (file == NULL && !saw_dashdash) {
            if (strcmp(a, "--bc") == 0) {
                if (i + 1 >= argc) {
                    emit_cli_error(SIU_E0702, "run --bc is missing the 'bytecode file' argument", "write siu run --bc hello.siuc", "run", o, sources);
                    return EXIT_USAGE;
                }
                o->bc_path = argv[++i];
                continue;
            }
            if (strcmp(a, "--json") == 0 || strcmp(a, "--no-warn") == 0 ||
                strcmp(a, "--trace") == 0 || strncmp(a, "--color=", 8) == 0 ||
                strncmp(a, "--max-errors=", 13) == 0 || strncmp(a, "--source-root=", 14) == 0 ||
                strncmp(a, "--max-steps=", 12) == 0) {
                int ekind = 0;
                if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
                    char msg[256];
                    if (ekind == 1) snprintf(msg, sizeof(msg), "Invalid value: '%s' (must be a positive integer or a valid enum value)", err ? err : a);
                    else snprintf(msg, sizeof(msg), "Unknown option '%s'", err ? err : a);
                    emit_cli_error(SIU_E0701, msg, "run supports --bc --json --no-warn --max-errors=N --max-steps=N --trace", "run", o, sources);
                    return EXIT_USAGE;
                }
                continue;
            }
#ifdef SIU_ENABLE_TEST_HOOKS
            if (strcmp(a, "--internal-fault=e9000") == 0) {
                internal_fault = true;
                continue;
            }
#endif
            if (strcmp(a, "--") == 0) {
                saw_dashdash = true;
                continue;
            }
            if (is_option(a)) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Unknown option '%s'", a);
                emit_cli_error(SIU_E0701, msg, "run supports --bc --json --no-warn --max-errors=N --max-steps=N --trace", "run", o, sources);
                return EXIT_USAGE;
            }
            file = a;
            continue;
        }
        /* Everything else is a program argument */
        if (prog_argc == 0) {
            prog_argv = (const char **)malloc(sizeof(char *) * (size_t)(argc - i));
            if (prog_argv == NULL) {
                fprintf(stderr, "siu: out of memory; cannot parse the arguments\n");
                return EXIT_RUNTIME;
            }
        }
        prog_argv[prog_argc++] = a;
    }

#ifdef SIU_ENABLE_TEST_HOOKS
    /* The test-hook injection does not depend on a source file or bytecode argument, so it must run before the argument guard */
    if (internal_fault) {
        DiagList dl;
        RenderOpts ro;
        Diagnostic *d;
        dl_init(&dl);
        d = dl_add(&dl, SEV_ERROR, PH_INTERNAL, SIU_E9000,
                   "Siu internal error: test-hook (error-wrapper test injection)");
        if (d != NULL) {
            diag_note(d, "This is a defect in Siu, not a problem in your code");
            diag_note(d, "Siu %s (author %s, build %s / %s)", SIU_VERSION, SIU_AUTHOR, __DATE__, __VERSION__);
            diag_note(d, "minimal reproduction: siu run --internal-fault=e9000");
        }
        fill_render_opts(&ro, o, sources);
        (void)diag_render_all(&dl, &ro, stderr);
        dl_free(&dl);
        free(prog_argv);
        return EXIT_RUNTIME;
    }
#endif

    /* `siu prog.sgi` is shorthand for `siu run --bc prog.sgi`: the suffix decides the path. */
    if (o->bc_path == NULL && file != NULL && has_suffix_ci(file, ".sgi")) {
        o->bc_path = file;
        file = NULL;
    }

    if (o->bc_path == NULL && file == NULL) {
        emit_cli_error(SIU_E0702, "run is missing the 'source file' argument", "write siu hello.siu", "run", o, sources);
        free(prog_argv);
        return EXIT_USAGE;
    }
    if (o->bc_path != NULL && file != NULL) {
        emit_cli_error(SIU_E0703, "'--bc' cannot be combined with a source file", "choose one: a source file or --bc bytecode", "run", o, sources);
        free(prog_argv);
        return EXIT_USAGE;
    }

    if (o->bc_path != NULL) {
        DiagList diags;
        RenderOpts ro;
        Program *prog;
        dl_init(&diags);
        prog = program_read_siuc(o->bc_path, &diags, sources);
        fill_render_opts(&ro, o, sources);
        (void)diag_render_all(&diags, &ro, stderr);
        if (prog == NULL) {
            int code = diag_has_input_error(&diags) ? EXIT_INPUT : EXIT_RUNTIME;
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
        {
            VM *vm = vm_new(prog, o->max_steps, o->trace);
            Value result = v_nil();
            Status st;
            int code = EXIT_OK;
            if (vm == NULL) {
                fprintf(stderr, "siu: out of memory; cannot create the virtual machine\n");
                program_free(prog);
                dl_free(&diags);
                free(prog_argv);
                return EXIT_RUNTIME;
            }
            vm_set_sources(vm, sources);
            vm_set_no_warn(vm, o->no_warn);
            if (prog_argc > 0) vm_set_argv(vm, prog_argc, (char **)prog_argv);
            st = vm_run(vm, &result);
            value_release(result);
            if (vm_exited(vm)) {
                code = vm_exit_code(vm);
            } else if (st != SIU_OK) {
                report_runtime_error(vm_error(vm), o, sources);
                code = EXIT_RUNTIME;
            } else if (vm_suppressed_warnings(vm) > 0 && o->no_warn && !o->json) {
                fprintf(stderr, "siu: hid %d warnings as requested by --no-warn\n", vm_suppressed_warnings(vm));
            }
            vm_free(vm);
            program_free(prog);
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
    }

    {
        DiagList diags;
        RenderOpts ro;
        Program *prog;
        dl_init(&diags);
        prog = compile_with_report(file, o, &diags, sources, &ro);
        if (prog == NULL) {
            int code;
            if (diag_has_input_error(&diags)) {
                code = EXIT_INPUT;
            } else {
                if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n",
                        dl_error_count(&diags), dl_warning_count(&diags));
                code = EXIT_COMPILE;
            }
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
        if (dl_error_count(&diags) > 0) {
            if (!o->json) fprintf(stderr, "siu: compilation failed: %d errors, %d warnings\n",
                    dl_error_count(&diags), dl_warning_count(&diags));
            program_free(prog);
            dl_free(&diags);
            free(prog_argv);
            return EXIT_COMPILE;
        }
        {
            VM *vm = vm_new(prog, o->max_steps, o->trace);
            Value result = v_nil();
            Status st;
            int code = EXIT_OK;
            if (vm == NULL) {
                fprintf(stderr, "siu: out of memory; cannot create the virtual machine\n");
                program_free(prog);
                dl_free(&diags);
                free(prog_argv);
                return EXIT_RUNTIME;
            }
            vm_set_sources(vm, sources);
            vm_set_no_warn(vm, o->no_warn);
            if (prog_argc > 0) vm_set_argv(vm, prog_argc, (char **)prog_argv);
            st = vm_run(vm, &result);
            value_release(result);
            if (vm_exited(vm)) {
                code = vm_exit_code(vm);
            } else if (st != SIU_OK) {
                report_runtime_error(vm_error(vm), o, sources);
                code = EXIT_RUNTIME;
            } else if (vm_suppressed_warnings(vm) > 0 && o->no_warn && !o->json) {
                fprintf(stderr, "siu: hid %d warnings as requested by --no-warn\n", vm_suppressed_warnings(vm));
            }
            vm_free(vm);
            program_free(prog);
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
    }
}

/* ---- REPL ---- */

/* The REPL keeps a small session: imports at the top, then declarations and
 * assignments that already ran. Every new input is compiled as
 * imports + body + input, so `let` bindings and functions survive between
 * lines while earlier print/expression statements do not run again. */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} ReplBuf;

static bool repl_grow(ReplBuf *b, size_t need) {
    char *p;
    size_t cap;
    if (b->len + need + 1 <= b->cap) return true;
    cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->len + need + 1) cap *= 2;
    p = (char *)realloc(b->data, cap);
    if (p == NULL) return false;
    b->data = p;
    b->cap = cap;
    return true;
}

static bool repl_add(ReplBuf *b, const char *s) {
    size_t n = strlen(s);
    if (!repl_grow(b, n)) return false;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static void repl_rstrip(ReplBuf *b) {
    while (b->len > 0) {
        char c = b->data[b->len - 1];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
        b->len--;
    }
    if (b->data != NULL) b->data[b->len] = '\0';
}

static void repl_clear(ReplBuf *b) {
    b->len = 0;
    if (b->data != NULL) b->data[0] = '\0';
}

static void repl_free(ReplBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void repl_trim_copy(const char *s, char *out, size_t cap) {
    const char *p = s;
    size_t n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    n = strlen(p);
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

static void repl_word(const char *s, char *out, size_t cap) {
    size_t i = 0;
    while (*s == ' ' || *s == '\t') s++;
    while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_') {
        if (i + 1 < cap) out[i++] = *s;
        s++;
    }
    out[i] = '\0';
}

static bool repl_keyword(const char *w) {
    static const char *kws[] = {
        "let", "fn", "if", "else", "while", "for", "in", "return", "break",
        "continue", "import", "export", "as", "and", "or", "not", "true", "false", "nil"
    };
    size_t i;
    for (i = 0; i < sizeof kws / sizeof kws[0]; i++) {
        if (strcmp(w, kws[i]) == 0) return true;
    }
    return false;
}

/* Bracket depth outside strings and comments; > 0 means keep reading. */
static int repl_depth(const char *s) {
    int depth = 0;
    bool instr = false, esc = false, line_comment = false, block_comment = false;
    for (; *s; s++) {
        if (line_comment) {
            if (*s == '\n') line_comment = false;
            continue;
        }
        if (block_comment) {
            if (*s == '*' && s[1] == '/') { block_comment = false; s++; }
            continue;
        }
        if (instr) {
            if (esc) esc = false;
            else if (*s == '\\') esc = true;
            else if (*s == '"') instr = false;
            continue;
        }
        if (*s == '/' && s[1] == '/') { line_comment = true; s++; continue; }
        if (*s == '/' && s[1] == '*') { block_comment = true; s++; continue; }
        if (*s == '"') { instr = true; continue; }
        if (*s == '(' || *s == '[' || *s == '{') depth++;
        else if (*s == ')' || *s == ']' || *s == '}') depth--;
    }
    return depth;
}

/* A top-level '=' that is not part of ==, <=, >=, != or a compound operator. */
static bool repl_top_assign(const char *s) {
    int depth = 0;
    bool instr = false, esc = false;
    char prev = '\0';
    for (; *s; s++) {
        if (instr) {
            if (esc) esc = false;
            else if (*s == '\\') esc = true;
            else if (*s == '"') instr = false;
            prev = *s;
            continue;
        }
        if (*s == '"') { instr = true; prev = *s; continue; }
        if (*s == '(' || *s == '[' || *s == '{') { depth++; prev = *s; continue; }
        if (*s == ')' || *s == ']' || *s == '}') { depth--; prev = *s; continue; }
        if (*s == '=' && depth == 0) {
            if (s[1] == '=') { s++; prev = '='; continue; }
            if (prev == '<' || prev == '>' || prev == '!' || prev == '=' ||
                prev == '+' || prev == '-' || prev == '*' || prev == '/' ||
                prev == '%' || prev == '&' || prev == '|' || prev == '^') {
                prev = '=';
                continue;
            }
            return true;
        }
        prev = *s;
    }
    return false;
}

/* Only these chunks go into the session; anything that prints is one-shot. */
static bool repl_keepable(const char *chunk) {
    char t[512];
    char w[32];
    size_t n;
    repl_trim_copy(chunk, t, sizeof t);
    if (t[0] == '\0') return false;
    repl_word(t, w, sizeof w);
    if (strcmp(w, "import") == 0 || strcmp(w, "export") == 0) {
        return strchr(t, '\n') == NULL;
    }
    if (strcmp(w, "fn") == 0) {
        n = strlen(t);
        return n > 0 && t[n - 1] == '}';
    }
    if (strcmp(w, "let") == 0 || strcmp(w, "const") == 0) {
        return strchr(t, '\n') == NULL;
    }
    return strchr(t, '\n') == NULL && repl_top_assign(t);
}

static bool repl_starts(const char *t, const char *pre) {
    while (*t == ' ' || *t == '\t') t++;
    return strncmp(t, pre, strlen(pre)) == 0;
}

static bool repl_echoable(const char *chunk) {
    char t[512];
    char w[32];
    repl_trim_copy(chunk, t, sizeof t);
    if (t[0] == '\0' || strchr(t, '\n') != NULL) return false;
    if (repl_keepable(t)) return false;
    /* Calls that already print must not be wrapped a second time. */
    if (repl_starts(t, "println(") || repl_starts(t, "print(") ||
        repl_starts(t, "os.exit(") || repl_starts(t, "assert(")) {
        return false;
    }
    if ((t[0] >= '0' && t[0] <= '9') || t[0] == '"' || t[0] == '(' ||
        t[0] == '[' || t[0] == '-' || t[0] == '!') {
        return true;
    }
    repl_word(t, w, sizeof w);
    if (w[0] == '\0') return false;
    if (strcmp(w, "true") == 0 || strcmp(w, "false") == 0 ||
        strcmp(w, "nil") == 0 || strcmp(w, "not") == 0) {
        return true;
    }
    if (repl_keyword(w)) return false;
    return true;
}

static char g_repl_path[SIU_PATH_BUF + 128];
static char g_repl_base[SIU_PATH_BUF + 64];
static unsigned long g_repl_seq;

static bool repl_make_path(void) {
#ifdef _WIN32
    char dir[MAX_PATH];
    if (GetTempPathA(MAX_PATH, dir) == 0) return false;
    snprintf(g_repl_base, sizeof g_repl_base, "%ssiu_repl_%lu", dir,
             (unsigned long)GetCurrentProcessId());
#else
    snprintf(g_repl_base, sizeof g_repl_base, "/tmp/siu_repl_%ld", (long)getpid());
#endif
    g_repl_seq = 0;
    return true;
}

static bool repl_write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    bool ok;
    if (f == NULL) return false;
    ok = fwrite(text, 1, strlen(text), f) == strlen(text);
    fclose(f);
    return ok;
}

/* Compile and run one file. 0 = ran, 1 = compile error, 2 = runtime error,
 * 3 = os.exit called. The caller owns the file. */
static int repl_exec_file(const char *path, Opts *o, SourceSet *sources, int *exit_out) {
    DiagList diags;
    RenderOpts ro;
    Program *prog;
    VM *vm;
    Value result;
    Status st;

    dl_init(&diags);
    prog = compile_with_report(path, o, &diags, sources, &ro);
    if (prog == NULL) {
        dl_free(&diags);
        return 1;
    }
    vm = vm_new(prog, o->max_steps, o->trace);
    if (vm == NULL) {
        fprintf(stderr, "siu: out of memory; cannot create the virtual machine\n");
        program_free(prog);
        dl_free(&diags);
        return 2;
    }
    vm_set_sources(vm, sources);
    vm_set_no_warn(vm, o->no_warn);
    result = v_nil();
    st = vm_run(vm, &result);
    value_release(result);
    if (vm_exited(vm)) {
        *exit_out = vm_exit_code(vm);
        vm_free(vm);
        program_free(prog);
        dl_free(&diags);
        return 3;
    }
    if (st != SIU_OK) {
        report_runtime_error(vm_error(vm), o, sources);
        vm_free(vm);
        program_free(prog);
        dl_free(&diags);
        return 2;
    }
    vm_free(vm);
    program_free(prog);
    dl_free(&diags);
    return 0;
}

/* 0 = ran, 1 = compile error, 2 = runtime error, 3 = os.exit called */
static int repl_eval(ReplBuf *imports, ReplBuf *body, const char *chunk, bool echo,
                     Opts *o, SourceSet *sources, int *exit_out) {
    ReplBuf src;
    int rc;
    bool ok = true;

    src.data = NULL;
    src.len = 0;
    src.cap = 0;
    if (imports->data != NULL) ok = ok && repl_add(&src, imports->data);
    if (body->data != NULL) ok = ok && repl_add(&src, body->data);
    if (echo) {
        char t[512];
        repl_trim_copy(chunk, t, sizeof t);
        if (strcmp(t, "nil") == 0) {
            ok = ok && repl_add(&src, "println(nil)\n");
        } else {
            /* Bind first, then print only a non-nil value: a void call such as
             * greet() must not add a spurious "nil" line after its own output. */
            ok = ok && repl_add(&src, "let __siu_repl_v = ");
            ok = ok && repl_add(&src, t);
            ok = ok && repl_add(&src, "\nif __siu_repl_v != nil { println(__siu_repl_v) }\n");
        }
    } else {
        ok = ok && repl_add(&src, chunk);
        ok = ok && repl_add(&src, "\n");
    }
    if (!ok) {
        repl_free(&src);
        fprintf(stderr, "siu: out of memory in the REPL\n");
        return 1;
    }
    snprintf(g_repl_path, sizeof g_repl_path, "%s_%lu.siu", g_repl_base, g_repl_seq++);
    if (!repl_write_file(g_repl_path, src.data)) {
        repl_free(&src);
        fprintf(stderr, "siu: cannot write the REPL buffer\n");
        return 1;
    }
    repl_free(&src);

    rc = repl_exec_file(g_repl_path, o, sources, exit_out);
    remove(g_repl_path);
    return rc;
}

/* A line that ends in an operator will not parse on its own; join the next
 * line with a space so the parser still sees one logical line. */
static bool repl_needs_more(const char *chunk) {
    char t[512];
    size_t n;
    repl_trim_copy(chunk, t, sizeof t);
    n = strlen(t);
    if (n == 0) return false;
    if (strchr("=+-*/%&|^,.<", t[n - 1]) != NULL) return true;
    if (n >= 3 && strcmp(t + n - 3, "and") == 0) return true;
    if (n >= 2 && strcmp(t + n - 2, "or") == 0) return true;
    if (n >= 3 && strcmp(t + n - 3, "not") == 0) return true;
    if (n >= 2 && strcmp(t + n - 2, "in") == 0) return true;
    return false;
}

static void repl_help(void) {
    printf("Commands:\n"
           "  :help            this text\n"
           "  :load FILE       compile and run FILE (does not join the session)\n"
           "  :reset           forget every binding\n"
           "  :show            print the session kept so far\n"
           "  :q, :quit        leave the REPL\n"
           "A line is compiled as soon as its brackets close. let/fn/import lines and\n"
           "assignments stay in the session; print statements run once. A bare\n"
           "expression such as 1+2 is echoed.\n");
}

static int cmd_repl(int argc, char **argv, Opts *o, SourceSet *sources) {
    ReplBuf imports, body, chunk;
    char line[4096];
    bool tty;
    bool join_next = false;
    (void)argc;
    (void)argv;

    imports.data = body.data = chunk.data = NULL;
    imports.len = imports.cap = body.len = body.cap = chunk.len = chunk.cap = 0;
    /* A REPL re-runs declarations on every line; unused-binding warnings are noise. */
    o->no_warn = true;
    o->quiet = true;

    if (!repl_make_path()) {
        fprintf(stderr, "siu: cannot locate a temporary directory for the REPL\n");
        return EXIT_IO;
    }

    tty =
#ifdef _WIN32
        _isatty(_fileno(stdin)) != 0;
#else
        isatty(STDIN_FILENO) != 0;
#endif

    if (tty) {
        printf("Siu 0.2.1 REPL - :help for commands, :q to quit\n");
        fflush(stdout);
    }

    for (;;) {
        int depth;
        int rc;
        bool echo;
        bool eof = false;
        int exit_code = 0;

        if (tty) {
            fputs(chunk.len > 0 ? "... " : "siu> ", stdout);
            fflush(stdout);
        }
        if (fgets(line, sizeof line, stdin) == NULL) {
            if (chunk.len > 0) {
                line[0] = '\0';
                eof = true;
            } else {
                break;
            }
        }

        if (chunk.len == 0 && line[0] == ':') {
            char cmd[64];
            repl_trim_copy(line, cmd, sizeof cmd);
            if (strcmp(cmd, ":q") == 0 || strcmp(cmd, ":quit") == 0 || strcmp(cmd, ":exit") == 0) {
                break;
            }
            if (strcmp(cmd, ":help") == 0) { repl_help(); continue; }
            if (strcmp(cmd, ":reset") == 0) {
                repl_clear(&imports);
                repl_clear(&body);
                printf("session cleared\n");
                continue;
            }
            if (strcmp(cmd, ":show") == 0) {
                if (imports.data) fputs(imports.data, stdout);
                if (body.data) fputs(body.data, stdout);
                continue;
            }
            if (strncmp(cmd, ":load ", 6) == 0) {
                const char *path = cmd + 6;
                char file[SIU_PATH_BUF];
                size_t n;
                while (*path == ' ' || *path == '\t') path++;
                n = strlen(path);
                if (n >= 2 && path[0] == '"' && path[n - 1] == '"') {
                    path++;
                    n -= 2;
                }
                if (n == 0 || n >= sizeof file) {
                    fprintf(stderr, "siu: :load needs a file path\n");
                    continue;
                }
                memcpy(file, path, n);
                file[n] = '\0';
                rc = repl_exec_file(file, o, sources, &exit_code);
                if (rc == 3) {
                    repl_free(&chunk);
                    repl_free(&imports);
                    repl_free(&body);
                    return exit_code;
                }
                continue;
            }
            fprintf(stderr, "siu: unknown REPL command, try :help\n");
            continue;
        }

        if (join_next) {
            char tmp[4096];
            repl_trim_copy(line, tmp, sizeof tmp);
            if (!repl_add(&chunk, " ") || !repl_add(&chunk, tmp)) {
                fprintf(stderr, "siu: out of memory in the REPL\n");
                break;
            }
            join_next = false;
        } else if (!repl_add(&chunk, line)) {
            fprintf(stderr, "siu: out of memory in the REPL\n");
            break;
        }
        depth = repl_depth(chunk.data);
        if (!eof && depth > 0 && line[0] != '\0') continue;
        if (!eof && depth == 0 && repl_needs_more(chunk.data) && line[0] != '\n') {
            repl_rstrip(&chunk);
            join_next = true;
            continue;
        }
        {
            char t[512];
            repl_trim_copy(chunk.data, t, sizeof t);
            if (t[0] == '\0') {
                repl_clear(&chunk);
                continue;
            }
        }

        echo = repl_echoable(chunk.data);
        rc = repl_eval(&imports, &body, chunk.data, echo, o, sources, &exit_code);
        if (rc == 3) {
            repl_clear(&chunk);
            repl_free(&chunk);
            repl_free(&imports);
            repl_free(&body);
            remove(g_repl_path);
            return exit_code;
        }
        if (rc == 0) {
            char t[512];
            char w[32];
            repl_trim_copy(chunk.data, t, sizeof t);
            repl_word(t, w, sizeof w);
            if (strcmp(w, "import") == 0 && strchr(t, '\n') == NULL) {
                if (!repl_add(&imports, t) || !repl_add(&imports, "\n")) {
                    fprintf(stderr, "siu: out of memory in the REPL\n");
                    break;
                }
            } else if (repl_keepable(t)) {
                if (!repl_add(&body, t) || !repl_add(&body, "\n")) {
                    fprintf(stderr, "siu: out of memory in the REPL\n");
                    break;
                }
            }
        }
        repl_clear(&chunk);
    }

    repl_free(&chunk);
    repl_free(&imports);
    repl_free(&body);
    remove(g_repl_path);
    return EXIT_OK;
}

/* ---- bytecode dump (decoder, not a decompiler) ---- */

static int cmd_dump(const char *path) {
    char err[256];
    err[0] = '\0';
    if (!siu_bc_dump(path, stdout, err, sizeof err)) {
        fprintf(stderr, "siu: dump: %s\n", err);
        return EXIT_COMPILE;
    }
    return EXIT_OK;
}

/* ---- tokens (docs/08 §3: machine-readable token stream) ---- */

static int cmd_tokens(int argc, char **argv, const Opts *o, SourceSet *sources) {
    const char *file = NULL;
    int json_mode = 0;
    int i;
    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--json") == 0) { json_mode = 1; continue; }
        if (a[0] == '-' && a[1] != '\0') {
            char msg[256];
            snprintf(msg, sizeof msg, "Unknown option '%s'", a);
            emit_cli_error(SIU_E0701, msg, "tokens supports only --json", "tokens", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "tokens accepts exactly one input file",
                           "write siu tokens a.siu [--json]", "tokens", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "tokens is missing the 'source file' argument",
                       "write siu tokens hello.siu [--json]", "tokens", o, sources);
        return EXIT_USAGE;
    }
    return siu_cmd_tokens(file, json_mode, sources);
}

/* ---- main ---- */

/* List every top-level subcommand (used for the closest-match suggestion on an unknown subcommand). */
static const char *kSubcommands[] = {
    "run", "build", "check", "tokens", "stdlib", "explain", "version", "help", NULL
};

/* Minimal edit distance (only to find the closest candidate for an unknown subcommand; stops early above 3). */
static int cli_edit_distance(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 20 || lb > 20) return 99;
    int prev[24], cur[24];
    for (size_t j = 0; j <= lb; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= la; i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= lb; j++) {
            int cost = (a[i-1] == b[j-1]) ? 0 : 1;
            int m = prev[j] + 1;
            if (cur[j-1] + 1 < m) m = cur[j-1] + 1;
            if (prev[j-1] + cost < m) m = prev[j-1] + cost;
            cur[j] = m;
        }
        memcpy(prev, cur, sizeof(prev));
    }
    return prev[lb];
}

/* Find the entry in kSubcommands closest to input; returns NULL unless the distance is <= 2. */
static const char *cli_nearest_subcommand(const char *input) {
    const char *best = NULL;
    int best_d = 99;
    for (int i = 0; kSubcommands[i] != NULL; i++) {
        int d = cli_edit_distance(input, kSubcommands[i]);
        if (d < best_d) { best_d = d; best = kSubcommands[i]; }
    }
    if (best_d <= 2) return best;
    return NULL;
}

int main(int argc, char **argv) {
    SourceSet *sources;
    Opts o;
    char **fwd = NULL;
    int fargc = 0;
    int code = EXIT_OK;
    int i;

    setup_console();
    opts_init(&o);

    if (argc < 2) {
        print_usage(stdout);
        return EXIT_OK;
    }

    sources = ss_new();
    if (sources == NULL) {
        fprintf(stderr, "siu: out of memory; cannot initialize\n");
        return EXIT_RUNTIME;
    }

    fwd = (char **)malloc(sizeof(char *) * (size_t)(argc + 3));
    if (fwd == NULL) {
        fprintf(stderr, "siu: out of memory; cannot parse the arguments\n");
        ss_free(sources);
        return EXIT_RUNTIME;
    }

    /* Help and version are flags; the old subcommand spellings still work. */
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "help") == 0) {
        code = cmd_help();
        goto done;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0) {
        code = cmd_version();
        goto done;
    }

    /* Tool commands: siu -stdlib / siu -explain CODE / siu -repl */
    if (strcmp(argv[1], "-repl") == 0 || strcmp(argv[1], "repl") == 0) {
        code = cmd_repl(argc, argv, &o, sources);
        goto done;
    }
    if (strcmp(argv[1], "-dump") == 0) {
        if (argc < 3) {
            fprintf(stderr, "siu: -dump needs a .sgi file\n");
            print_usage(stderr);
            code = EXIT_USAGE;
        } else {
            code = cmd_dump(argv[2]);
        }
        goto done;
    }
    if (strcmp(argv[1], "-stdlib") == 0) {
        fwd[0] = argv[0];
        fwd[1] = (char *)"stdlib";
        fwd[2] = (char *)"list";
        fargc = 3;
        for (i = 2; i < argc; i++) fwd[fargc++] = argv[i];
        code = cmd_stdlib(fargc, fwd, &o, sources);
        goto done;
    }
    if (strcmp(argv[1], "-explain") == 0) {
        fwd[0] = argv[0];
        fwd[1] = (char *)"explain";
        fargc = 2;
        for (i = 2; i < argc; i++) fwd[fargc++] = argv[i];
        code = cmd_explain(fargc, fwd);
        goto done;
    }

    /* Legacy subcommands stay as hidden aliases: existing scripts and the acceptance gates call them. */
    if (strcmp(argv[1], "stdlib") == 0) {
        code = cmd_stdlib(argc, argv, &o, sources);
    } else if (strcmp(argv[1], "explain") == 0) {
        code = cmd_explain(argc, argv);
    } else if (strcmp(argv[1], "build") == 0) {
        code = cmd_build(argc, argv, &o, sources);
    } else if (strcmp(argv[1], "check") == 0) {
        code = cmd_check(argc, argv, &o, sources);
    } else if (strcmp(argv[1], "run") == 0) {
        code = cmd_run(argc, argv, &o, sources);
    } else if (strcmp(argv[1], "tokens") == 0) {
        code = cmd_tokens(argc, argv, &o, sources);
    } else if (is_option(argv[1])) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Unknown option '%s'", argv[1]);
        emit_cli_error(SIU_E0701, msg, "see siu --help for the command line", NULL, &o, sources);
        print_usage(stderr);
        code = EXIT_USAGE;
    } else {
        /* New grammar: the first argument is the file, the mode comes from trailing flags. */
        const char *file = argv[1];
        int mode = 0;               /* 0 run, 1 check, 2 tokens, 3 build */
        char emit_flag[32];
        bool have_emit = false;
        bool bad = false;
        emit_flag[0] = '\0';

        for (i = 2; i < argc; i++) {
            const char *a = argv[i];
            if (strcmp(a, "-check") == 0) {
                mode = 1;
            } else if (strcmp(a, "-tokens") == 0) {
                mode = 2;
            } else if (strcmp(a, "-o") == 0 || strcmp(a, "--pc") == 0) {
                mode = 3;
            } else if (strncmp(a, "--pc=", 5) == 0) {
                const char *v = a + 5;
                mode = 3;
                if (strcmp(v, "exe") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=exe");
                } else if (strcmp(v, "nat") == 0 || strcmp(v, "native") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=native");
                } else if (strcmp(v, "sgi") == 0 || strcmp(v, "siuc") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=siuc");
                } else if (strcmp(v, "elf") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=native");
                } else if (strcmp(v, "elfvm") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=elf");
                } else if (strcmp(v, "both") == 0) {
                    snprintf(emit_flag, sizeof emit_flag, "--emit=both");
                } else {
                    char msg[256];
                    snprintf(msg, sizeof(msg), "Unknown output format '%s'", a);
                    emit_cli_error(SIU_E0701, msg, "use --pc=exe, --pc=nat, --pc=elf or --pc=sgi", "build", &o, sources);
                    bad = true;
                    break;
                }
                have_emit = true;
            }
        }

        if (bad) {
            code = EXIT_USAGE;
            goto done;
        }

        /* A typo like `siu biuld a.siu` now lands here as a file name; say what was probably meant. */
        if (!has_suffix_ci(file, ".siu") && !has_suffix_ci(file, ".sgi")) {
            const char *suggest = cli_nearest_subcommand(file);
            if (suggest != NULL) {
                char msg[256];
                char helpbuf[256];
                snprintf(msg, sizeof(msg), "Unknown command or file '%s'", file);
                snprintf(helpbuf, sizeof(helpbuf),
                         "did you mean 'siu %s'? a file argument must end in .siu or .sgi", suggest);
                emit_cli_error(SIU_E0704, msg, helpbuf, NULL, &o, sources);
                code = EXIT_USAGE;
                goto done;
            }
        }

        fwd[0] = argv[0];
        fwd[1] = (char *)(mode == 1 ? "check" : mode == 2 ? "tokens" : mode == 3 ? "build" : "run");
        fargc = 2;
        fwd[fargc++] = (char *)file;
        for (i = 2; i < argc; i++) {
            const char *a = argv[i];
            if (mode == 1 && strcmp(a, "-check") == 0) continue;
            if (mode == 2 && strcmp(a, "-tokens") == 0) continue;
            if (mode == 3 && strncmp(a, "--pc=", 5) == 0) {
                if (have_emit) fwd[fargc++] = emit_flag;
                continue;
            }
            fwd[fargc++] = argv[i];
        }

        if (mode == 0) {
            code = cmd_run(fargc, fwd, &o, sources);
        } else if (mode == 1) {
            code = cmd_check(fargc, fwd, &o, sources);
        } else if (mode == 2) {
            code = cmd_tokens(fargc, fwd, &o, sources);
        } else {
            code = cmd_build(fargc, fwd, &o, sources);
        }
    }

done:
    free(fwd);
    ss_free(sources);
    return code;
}
