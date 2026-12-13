/* Siu 命令行入口（docs/01 §5, docs/03 §6）
 * 只做参数解析、子命令分发、退出码与 stdout/stderr 纪律；不含任何语言语义。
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
#ifdef _WIN32
#include "nativegen.h"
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
#else
#define siu_stricmp strcasecmp
#define SIU_PATH_BUF 4096
#endif

typedef struct Opts {
    bool        json;
    bool        no_warn;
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
    o->trace = false;
    o->verify = false;
    o->max_errors = SIU_DEFAULT_MAX_ERRORS;
    o->color = "auto";
    o->source_root = NULL;
    o->max_steps = 0;
    o->bc_path = NULL;
    o->out_path = NULL;
#ifdef _WIN32
    o->emit = "both";
#else
    o->emit = "siuc";
#endif
}

static void setup_console(void) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    /* stdio 三句柄统一二进制：不做 CRLF<->LF 翻译、不把 0x1A(Ctrl+Z) 当 EOF。
     * 换行符由 Siu 自己决定（println 写 '\n'），与 fs 二进制读写一致。 */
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
    ro->trace = o->trace;
    ro->max_errors = o->max_errors;
    ro->source_root = o->source_root;
    ro->sources = sources;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "Siu 0.1.0 —— 编译型轻量语言（作者 SuiYe_TR）\n"
        "\n"
        "用法:\n"
        "  siu run   <file.siu | --bc file.siuc> [程序参数...]\n"
        "  siu build <file.siu> [-o <base>] [--emit=exe|siuc|both|native]\n"
        "  siu check <file.siu>\n"
        "  siu tokens <file.siu> [--json]\n"
        "  siu stdlib list [--json] [--verify]\n"
        "  siu explain <错误码> | --list\n"
        "  siu version\n"
        "  siu help\n"
        "\n"
        "通用选项:\n"
        "  --color=auto|always|never   默认 auto\n"
        "  --json                      诊断以 JSONL 输出到 stderr\n"
        "  --no-warn                   隐藏警告（会打印隐藏条数）\n"
        "  --max-errors=N              最多渲染 N 条错误，默认 20\n"
        "  --source-root=DIR           运行 .siuc 时定位源码\n"
        "  --max-steps=N               VM 指令步数上限，0=不限\n"
        "  --trace                     运行期错误打印局部变量\n"
        "build 选项:\n"
        "  --emit=exe|siuc|both|native 默认 both(Windows)：同时产 <base>.exe 与 <base>.siuc\n"
        "                              native：AST 直接生成 x64 机器码、手写 PE（体积小，不内嵌解释器镜像）\n"
        "  -o <base>                   输出基名(可省略 .exe/.siuc 后缀)\n");
}

static void print_usage_for(const char *cmd, FILE *out) {
    if (strcmp(cmd, "run") == 0) {
        fprintf(out, "用法: siu run <file.siu | --bc file.siuc> [程序参数...]\n"
                     "选项: --json --no-warn --max-errors=N --source-root=DIR --max-steps=N --trace --color=...\n");
    } else if (strcmp(cmd, "build") == 0) {
        fprintf(out, "用法: siu build <file.siu> [-o <base>] [--emit=exe|siuc|both|native]\n"
                     "选项: --json --no-warn --max-errors=N --color=...\n");
    } else if (strcmp(cmd, "check") == 0) {
        fprintf(out, "用法: siu check <file.siu>\n"
                     "选项: --json --no-warn --max-errors=N --color=...\n");
    } else if (strcmp(cmd, "tokens") == 0) {
        fprintf(out, "用法: siu tokens <file.siu> [--json]\n"
                     "选项: --json（token 流以 JSONL 输出到 stdout）\n");
    } else if (strcmp(cmd, "stdlib") == 0) {
        fprintf(out, "用法: siu stdlib list [--json] [--verify]\n");
    } else if (strcmp(cmd, "explain") == 0) {
        fprintf(out, "用法: siu explain <错误码> | siu explain --list\n");
    } else {
        print_usage(out);
    }
}

/* ---- CLI 诊断 ---- */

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

/* ---- 参数解析 ---- */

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

/* 返回 false 表示遇到未知选项（err_opt 指向它，err_kind=0）或非法值（err_kind=1） */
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

/* ---- 版本 / 帮助 ---- */

static int cmd_version(void) {
    printf("siu %s\n", SIU_VERSION);
    printf("作者 %s\n", SIU_AUTHOR);
    printf("编译器: %s\n", __VERSION__);
    printf("构建日期: %s %s\n", __DATE__, __TIME__);
    printf("字节码版本: %d\n", SIU_BC_VERSION);
    return EXIT_OK;
}

static int cmd_help(void) {
    print_usage(stdout);
    return EXIT_OK;
}

/* ---- explain ---- */

static const char *phase_label(const char *phase) {
    if (phase == NULL) return "未知";
    if (strcmp(phase, "lex") == 0) return "词法";
    if (strcmp(phase, "parse") == 0) return "语法";
    if (strcmp(phase, "resolve") == 0) return "解析";
    if (strcmp(phase, "compile") == 0) return "编译";
    if (strcmp(phase, "runtime") == 0) return "运行期";
    if (strcmp(phase, "io") == 0) return "I/O";
    if (strcmp(phase, "cli") == 0) return "命令行";
    if (strcmp(phase, "bytecode") == 0) return "字节码";
    if (strcmp(phase, "internal") == 0) return "内部";
    return phase;
}

/* 把用户输入的错误码规范化成码表规范形 "SIU-E####"/"SIU-W####"。
 * 仅做 ASCII 大小写折叠；无前缀时补 "SIU-"。不做模糊匹配。设计见 build/explain_design.md。 */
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
        return; /* 已带 SIU- 前缀 */
    }
    if (n + 5 <= cap) {
        memmove(out + 4, out, n + 1);
        out[0] = 'S'; out[1] = 'I'; out[2] = 'U'; out[3] = '-';
    }
    /* 缓冲不足时保持折叠但未补前缀的串，查表自然不命中 → 64，安全 */
}

static int cmd_explain(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[2], "--list") == 0) {
        size_t n = errors_count();
        size_t i;
        for (i = 0; i < n; i++) {
            const ErrorInfo *e = errors_at(i);
            printf("%-10s %-6s %s\n", e->code, phase_label(e->phase), e->title);
        }
        printf("共 %zu 个错误/警告码\n", n);
        return EXIT_OK;
    }
    if (argc < 3) {
        fprintf(stderr, "siu: explain 缺少错误码（用 siu explain --list 查看全部）\n");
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
            fprintf(stderr, "siu: 没有错误码 “%s”（用 siu explain --list 查看全部）\n", argv[2]);
            return EXIT_USAGE;
        }
        printf("%-10s %s  %s\n", e->code, phase_label(e->phase), e->title);
        if (e->message_template != NULL) {
            printf("消息模板：%s\n", e->message_template);
        }
        if (e->ncauses > 0) {
            printf("常见场景：\n");
            for (k = 0; k < e->ncauses; k++) printf("  %d) %s\n", k + 1, e->causes[k]);
        }
        if (e->nfixes > 0) {
            printf("修复：\n");
            for (k = 0; k < e->nfixes; k++) printf("  - %s\n", e->fixes[k]);
        }
        if (e->nrelated > 0) {
            printf("相关：");
            for (k = 0; k < e->nrelated; k++) {
                if (k > 0) printf(", ");
                printf("%s", e->related[k]);
            }
            printf("\n");
        }
        printf("help 策略：%s\n", e->help_policy != NULL ? e->help_policy : "optional");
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
            fprintf(stderr, "siu: 内存不足，无法导出清单\n");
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
            fprintf(stderr, "siu: 内存不足，无法序列化清单\n");
            return EXIT_RUNTIME;
        }
        printf("%s\n", text);
        free(text);
        jv_free(root);
        return EXIT_OK;
    }

    printf("SIU 标准库 v%s：%zu 个函数\n", SIU_VERSION, n);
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
        emit_cli_error(SIU_E0704, "stdlib 只支持子命令 list", "用 siu stdlib list", "stdlib", o, sources);
        return EXIT_USAGE;
    }
    for (i = 3; i < argc; i++) {
        int ekind = 0;
        if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
            char msg[256];
            if (ekind == 1) snprintf(msg, sizeof(msg), "值非法：“%s”（必须是正整数或合法枚举值）", err != NULL ? err : argv[i]);
            else snprintf(msg, sizeof(msg), "未知选项 “%s”", err != NULL ? err : argv[i]);
            emit_cli_error(SIU_E0701, msg, "只支持 --json 与 --verify", "stdlib", o, sources);
            return EXIT_USAGE;
        }
    }
    return cmd_stdlib_list(o, sources);
}

/* ---- 编译辅助 ---- */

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

/* 把整个文件读进内存（调用方 siu_free）。失败返回 NULL。 */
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

/* 路径可读即可，读完立刻关闭（原来用 fopen 探测会漏句柄）。 */
static int file_ok(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* 定位运行时镜像 runtime/siurt_image.bin。写入 buf 并返回 buf；找不到返回 NULL。 */
static const char *locate_runtime_image(char *buf, size_t cap)
{
    const char *env = getenv("SIU_RUNTIME_IMAGE");
    if (env && env[0] && file_ok(env)) {
        snprintf(buf, cap, "%s", env);
        return buf;
    }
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
            if (used > 0 && (size_t)used + 24 < cap) {
                memcpy(buf + used, "runtime\\siurt_image.bin", 24);
                if (file_ok(buf)) return buf;
            }
            /* exe 放在 build\ 这类子目录里时，再退一级找 <parent>\runtime\...，
             * 这样在 build 目录下直接跑 .\siu.exe 也能构建原生。 */
            {
                char up[MAX_PATH];
                snprintf(up, sizeof up, "%s", self);
                size_t l = strlen(up);
                if (l && up[l - 1] == '\\') up[l - 1] = '\0';
                char *s2 = strrchr(up, '\\');
                if (s2 && s2 > up) {
                    *(s2 + 1) = '\0';
                    int used2 = snprintf(buf, cap, "%sruntime\\siurt_image.bin", up);
                    if (used2 > 0 && (size_t)used2 < cap && file_ok(buf)) return buf;
                }
            }
        }
    }
#endif
    return NULL;
}

/* 收集 Program 用到的源码文件，打包成源码包 blob（调用方 siu_free）。 */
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
    char siuc_path[1100];
    char exe_path[1100];
    char tmp_siuc[1120];
    DiagList diags;
    RenderOpts ro;
    Program *prog;
    bool want_siuc, want_exe;

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strncmp(a, "--emit=", 7) == 0) {
            const char *v = a + 7;
            if (strcmp(v, "exe") == 0 || strcmp(v, "siuc") == 0 || strcmp(v, "both") == 0 ||
                strcmp(v, "native") == 0) {
                o->emit = v;
                continue;
            }
            emit_cli_error(SIU_E0701, "build --emit 只接受 exe|siuc|both|native",
                           "写成 --emit=both", "build", o, sources);
            return EXIT_USAGE;
        }
        if (strcmp(a, "--json") == 0 || strcmp(a, "--no-warn") == 0 ||
            strcmp(a, "--trace") == 0 || strncmp(a, "--color=", 8) == 0 ||
            strncmp(a, "--max-errors=", 13) == 0 || strncmp(a, "--source-root=", 14) == 0) {
            int ekind = 0;
            if (!parse_common(argc, argv, &i, o, &err, &ekind)) {
                char msg[256];
                if (ekind == 1) snprintf(msg, sizeof(msg), "值非法：“%s”（必须是正整数或合法枚举值）", err ? err : a);
                else snprintf(msg, sizeof(msg), "未知选项 “%s”", err ? err : a);
                emit_cli_error(SIU_E0701, msg, "build 支持 --emit=exe|siuc|both -o", "build", o, sources);
                return EXIT_USAGE;
            }
            continue;
        }
        if (strcmp(a, "-o") == 0) {
            if (i + 1 >= argc) {
                emit_cli_error(SIU_E0702, "build 缺少参数 “输出基名”", "写成 siu build a.siu -o dist/a", "build", o, sources);
                return EXIT_USAGE;
            }
            o->out_path = argv[++i];
            continue;
        }
        if (is_option(a)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "未知选项 “%s”", a);
            emit_cli_error(SIU_E0701, msg, "build 支持 --emit=exe|siuc|both -o <base>", "build", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "build 只接受一个输入文件", "用 -o 指定输出基名", "build", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "build 缺少参数 “源文件”", "写成 siu build hello.siu", "build", o, sources);
        return EXIT_USAGE;
    }

    /* 计算输出基名 */
    if (o->out_path != NULL) {
        size_t len = strlen(o->out_path);
        if (len >= sizeof(base) - 1) len = sizeof(base) - 2;
        memcpy(base, o->out_path, len);
        base[len] = '\0';
        size_t blen = strlen(base);
        if (blen > 5 && siu_stricmp(base + blen - 5, ".siuc") == 0) base[blen - 5] = '\0';
        else if (blen > 4 && siu_stricmp(base + blen - 4, ".exe") == 0) base[blen - 4] = '\0';
    } else {
        size_t len = strlen(file);
        if (len > 4 && siu_stricmp(file + len - 4, ".siu") == 0) {
            if (len >= sizeof(base) - 1) len = sizeof(base) - 2;
            memcpy(base, file, len - 4);
            base[len - 4] = '\0';
        } else {
            snprintf(base, sizeof(base), "%s", file);
        }
    }
    snprintf(siuc_path, sizeof(siuc_path), "%s.siuc", base);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", base);
    snprintf(tmp_siuc, sizeof(tmp_siuc), "%s.wsiuc.tmp", base);

    want_siuc = (strcmp(o->emit, "siuc") == 0 || strcmp(o->emit, "both") == 0);
    want_exe = (strcmp(o->emit, "exe") == 0 || strcmp(o->emit, "both") == 0);

    /* --emit=native：Siu AST -> x64 机器码 -> 手写 PE（不内嵌解释器镜像，
     * 不产 .siud 节）。独立入口，完全不改动 exe/siuc/both 的既有语义。
     * 仅 Windows：nativegen.c 产出 PE32+；POSIX 下回退到普通 siuc 编译。 */
#ifdef _WIN32
    if (strcmp(o->emit, "native") == 0) {
        DiagList nd;
        RenderOpts rn;
        dl_init(&nd);
        snprintf(exe_path, sizeof(exe_path), "%s.exe", base);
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
            fprintf(stderr, "siu: 生成原生 exe 失败：%s\n", exe_path);
            return EXIT_IO;
        }
        {
            FILE *f = fopen(exe_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: 已生成原生 EXE %s (%ld 字节)\n", exe_path, sz);
        }
        return EXIT_OK;
    }
#else
    if (strcmp(o->emit, "native") == 0) {
        fprintf(stderr, "siu: --emit native 仅在 Windows 支持（生成 PE32+）；POSIX 下按 siuc 编译\n");
        o->emit = "siuc";
    }
#endif

    dl_init(&diags);
    prog = compile_with_report(file, o, &diags, sources, &ro);
    if (prog == NULL) {
        if (diag_has_input_error(&diags)) {
            if (!o->json) fprintf(stderr, "siu: 无法读取输入文件：%s\n", file);
            dl_free(&diags);
            return EXIT_INPUT;
        }
        if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    if (dl_error_count(&diags) > 0) {
        program_free(prog);
        if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    /* 编译成功；之后任何产物失败都先清理临时文件，不留半截。 */

    /* 1) 先把 .siuc 写到临时文件 */
    {
        WriteInfo wi;
        char errbuf[256];
        wi.entry_path = file;
        wi.source_root = o->source_root;
        errbuf[0] = '\0';
        if (!program_write_siuc(prog, tmp_siuc, &wi, errbuf, sizeof(errbuf))) {
            fprintf(stderr, "siu: 写入字节码失败：%s\n", errbuf);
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
            fprintf(stderr, "siu: 无法读取临时字节码\n");
            rc = EXIT_IO; goto publish;
        }
        srcpkg = collect_source_package(prog, sources, &srcpkg_len);
        if (!locate_runtime_image(imgbuf, sizeof(imgbuf))) {
            fprintf(stderr,
                    "siu: 找不到运行时镜像 runtime%csiurt_image.bin\n"
                    "     已尝试：当前目录、siu.exe 所在目录、siu.exe 的上一级目录\n"
                    "     可以设环境变量 SIU_RUNTIME_IMAGE 指向该文件\n", '/');
            rc = EXIT_IO; goto publish;
        }
        perr[0] = '\0';
        if (!pe_build_exe(imgbuf, siuc_mem, siuc_len, srcpkg, srcpkg_len,
                          exe_path, perr, sizeof(perr))) {
            fprintf(stderr, "siu: 生成 exe 失败：%s\n", perr);
            rc = EXIT_IO; goto publish;
        }
    }

publish:
    if (rc == EXIT_OK && want_siuc) {
        remove(siuc_path);
        if (rename(tmp_siuc, siuc_path) != 0) {
            fprintf(stderr, "siu: 发布 “%s” 失败\n", siuc_path);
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
            printf("siu: 已生成字节码 %s (%ld 字节)\n", siuc_path, sz);
        }
        if (want_exe) {
            FILE *f = fopen(exe_path, "rb");
            long sz = 0;
            if (f) { fseek(f, 0, SEEK_END); sz = ftell(f); fclose(f); }
            printf("siu: 已生成原生 EXE %s (%ld 字节)\n", exe_path, sz);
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
                if (ekind == 1) snprintf(msg, sizeof(msg), "值非法：“%s”（必须是正整数或合法枚举值）", err ? err : a);
                else snprintf(msg, sizeof(msg), "未知选项 “%s”", err ? err : a);
                emit_cli_error(SIU_E0701, msg, "check 支持 --json --no-warn --max-errors=N", "check", o, sources);
                return EXIT_USAGE;
            }
            continue;
        }
        if (is_option(a)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "未知选项 “%s”", a);
            emit_cli_error(SIU_E0701, msg, "check 只接受一个源文件", "check", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "check 只接受一个输入文件", "写成 siu check hello.siu", "check", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "check 缺少参数 “源文件”", "写成 siu check hello.siu", "check", o, sources);
        return EXIT_USAGE;
    }

    dl_init(&diags);
    prog = compile_with_report(file, o, &diags, sources, &ro);
    if (prog == NULL) {
        if (diag_has_input_error(&diags)) {
            dl_free(&diags);
            return EXIT_INPUT;
        }
        if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    program_free(prog);
    if (dl_error_count(&diags) > 0) {
        if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n", dl_error_count(&diags), dl_warning_count(&diags));
        dl_free(&diags);
        return EXIT_COMPILE;
    }
    if (!o->json) fprintf(stderr, "siu: 检查通过：%s（%d 个错误，%d 个警告）\n", file,
            dl_error_count(&diags), dl_warning_count(&diags));
    dl_free(&diags);
    return EXIT_OK;
}

/* ---- run ---- */

static void report_runtime_error(const Diagnostic *d, Opts *o, SourceSet *sources) {
    RenderOpts ro;
    fill_render_opts(&ro, o, sources);
    if (d != NULL) diag_render_one(d, &ro, stderr);
    if (!o->json) fprintf(stderr, "siu: 运行失败（退出码 %d）\n", EXIT_RUNTIME);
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
                    emit_cli_error(SIU_E0702, "run --bc 缺少参数 “字节码文件”", "写成 siu run --bc hello.siuc", "run", o, sources);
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
                    if (ekind == 1) snprintf(msg, sizeof(msg), "值非法：“%s”（必须是正整数或合法枚举值）", err ? err : a);
                    else snprintf(msg, sizeof(msg), "未知选项 “%s”", err ? err : a);
                    emit_cli_error(SIU_E0701, msg, "run 支持 --bc --json --no-warn --max-errors=N --max-steps=N --trace", "run", o, sources);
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
                snprintf(msg, sizeof(msg), "未知选项 “%s”", a);
                emit_cli_error(SIU_E0701, msg, "run 支持 --bc --json --no-warn --max-errors=N --max-steps=N --trace", "run", o, sources);
                return EXIT_USAGE;
            }
            file = a;
            continue;
        }
        /* 其余全部是程序参数 */
        if (prog_argc == 0) {
            prog_argv = (const char **)malloc(sizeof(char *) * (size_t)(argc - i));
            if (prog_argv == NULL) {
                fprintf(stderr, "siu: 内存不足，无法解析参数\n");
                return EXIT_RUNTIME;
            }
        }
        prog_argv[prog_argc++] = a;
    }

#ifdef SIU_ENABLE_TEST_HOOKS
    /* test-hook 注入不依赖源文件/字节码参数，必须在参数守卫之前处理 */
    if (internal_fault) {
        DiagList dl;
        RenderOpts ro;
        Diagnostic *d;
        dl_init(&dl);
        d = dl_add(&dl, SEV_ERROR, PH_INTERNAL, SIU_E9000,
                   "Siu 内部错误：test-hook（错误包装器测试注入）");
        if (d != NULL) {
            diag_note(d, "这是 Siu 的缺陷，不是你的代码问题");
            diag_note(d, "Siu %s（作者 %s，构建 %s / %s）", SIU_VERSION, SIU_AUTHOR, __DATE__, __VERSION__);
            diag_note(d, "最小复现：siu run --internal-fault=e9000");
        }
        fill_render_opts(&ro, o, sources);
        (void)diag_render_all(&dl, &ro, stderr);
        dl_free(&dl);
        free(prog_argv);
        return EXIT_RUNTIME;
    }
#endif

    if (o->bc_path == NULL && file == NULL) {
        emit_cli_error(SIU_E0702, "run 缺少参数 “源文件”", "写成 siu run hello.siu", "run", o, sources);
        free(prog_argv);
        return EXIT_USAGE;
    }
    if (o->bc_path != NULL && file != NULL) {
        emit_cli_error(SIU_E0703, "“--bc” 不能和源文件一起使用", "二选一：源文件 或 --bc 字节码", "run", o, sources);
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
                fprintf(stderr, "siu: 内存不足，无法创建虚拟机\n");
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
                fprintf(stderr, "siu: 已按 --no-warn 隐藏 %d 条警告\n", vm_suppressed_warnings(vm));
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
                if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n",
                        dl_error_count(&diags), dl_warning_count(&diags));
                code = EXIT_COMPILE;
            }
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
        if (dl_error_count(&diags) > 0) {
            if (!o->json) fprintf(stderr, "siu: 编译失败：%d 个错误，%d 个警告\n",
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
                fprintf(stderr, "siu: 内存不足，无法创建虚拟机\n");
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
                fprintf(stderr, "siu: 已按 --no-warn 隐藏 %d 条警告\n", vm_suppressed_warnings(vm));
            }
            vm_free(vm);
            program_free(prog);
            dl_free(&diags);
            free(prog_argv);
            return code;
        }
    }
}

/* ---- tokens（docs/08 §3：机器可读 token 流） ---- */

static int cmd_tokens(int argc, char **argv, const Opts *o, SourceSet *sources) {
    const char *file = NULL;
    int json_mode = 0;
    int i;
    for (i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--json") == 0) { json_mode = 1; continue; }
        if (a[0] == '-' && a[1] != '\0') {
            char msg[256];
            snprintf(msg, sizeof msg, "未知选项 “%s”", a);
            emit_cli_error(SIU_E0701, msg, "tokens 只支持 --json", "tokens", o, sources);
            return EXIT_USAGE;
        }
        if (file != NULL) {
            emit_cli_error(SIU_E0701, "tokens 只接受一个输入文件",
                           "写成 siu tokens a.siu [--json]", "tokens", o, sources);
            return EXIT_USAGE;
        }
        file = a;
    }
    if (file == NULL) {
        emit_cli_error(SIU_E0702, "tokens 缺少参数 “源文件”",
                       "写成 siu tokens hello.siu [--json]", "tokens", o, sources);
        return EXIT_USAGE;
    }
    return siu_cmd_tokens(file, json_mode, sources);
}

/* ---- main ---- */

/* 列出全部顶层子命令（用于未知子命令时的“最相近”建议）。 */
static const char *kSubcommands[] = {
    "run", "build", "check", "tokens", "stdlib", "explain", "version", "help", NULL
};

/* 极简编辑距离（仅用于给未知子命令找“最相近”候选；上限 3 提前退出）。 */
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

/* 在 kSubcommands 里找与 input 最相近的；距离 <= 2 才返回，否则 NULL。 */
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
    int code;

    setup_console();
    opts_init(&o);

    if (argc < 2) {
        print_usage(stdout);
        return EXIT_OK;
    }

    sources = ss_new();
    if (sources == NULL) {
        fprintf(stderr, "siu: 内存不足，无法初始化\n");
        return EXIT_RUNTIME;
    }

    if (strcmp(argv[1], "version") == 0) {
        code = cmd_version();
    } else if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 ||
               strcmp(argv[1], "-h") == 0) {
        code = cmd_help();
    } else if (strcmp(argv[1], "explain") == 0) {
        code = cmd_explain(argc, argv);
    } else if (strcmp(argv[1], "stdlib") == 0) {
        code = cmd_stdlib(argc, argv, &o, sources);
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
        snprintf(msg, sizeof(msg), "未知选项 “%s”（它不是子命令）", argv[1]);
        emit_cli_error(SIU_E0701, msg, "用 siu help 查看全部子命令", NULL, &o, sources);
        print_usage(stderr);
        code = EXIT_USAGE;
    } else {
        char msg[256];
        char helpbuf[256];
        const char *suggest = cli_nearest_subcommand(argv[1]);
        snprintf(msg, sizeof(msg), "未知子命令 “%s”", argv[1]);
        if (suggest != NULL) {
            snprintf(helpbuf, sizeof(helpbuf),
                     "是不是想写 “siu %s”？可用子命令：run build check tokens stdlib explain version help", suggest);
        } else {
            snprintf(helpbuf, sizeof(helpbuf), "可用子命令：run build check tokens stdlib explain version help");
        }
        emit_cli_error(SIU_E0704, msg, helpbuf, NULL, &o, sources);
        code = EXIT_USAGE;
    }

    ss_free(sources);
    return code;
}
