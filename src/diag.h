/* Siu 诊断模型与渲染（docs/03 硬契约）
 * 本文件只负责"构造 + 渲染"，不做任何语义判断。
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

const char *phase_name(Phase p);       /* "lex"/"parse"/... 用于 JSON */

typedef struct Span {
    const char *file;      /* 驻留字符串，1 基行列 */
    int         line;
    int         col;
    int         end_line;
    int         end_col;   /* 开区间右端（column + 长度） */
} Span;

Span span_make(const char *file, int line, int col, int end_line, int end_col);
Span span_none(void);
bool span_valid(Span s);

typedef struct Label {
    Span        span;
    const char *label;     /* 可为 NULL */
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
    const char *code;      /* 驻留字符串，如 "SIU-E0501" */
    char    *message;
    char    *help;         /* 可为 NULL */

    char    *notes[3];
    int      nnotes;

    Label    primary;
    Label    secondary[4];
    int      nsecondary;

    TraceFrame trace[64];
    int        ntrace;

    char    *extra;        /* 预构建的 JSON 对象文本，如 {"operator":"+"}；可为 NULL */
} Diagnostic;

typedef struct DiagList {
    Diagnostic *items;
    int         len;
    int         cap;
    int         errors;
    int         warnings;
    int         total_errors;        /* 真实总数（含超出硬上限后未能入表的） */
    int         total_warnings;
    int         suppressed_warnings; /* --no-warn 时隐藏的条数（渲染时统计） */
    bool        hard_capped;         /* 达到 SIU_MAX_DIAGS */
} DiagList;

void        dl_init(DiagList *dl);
void        dl_free(DiagList *dl);
/* 返回 NULL 表示已达硬上限（SIU_MAX_DIAGS），调用方应停止再产生诊断 */
Diagnostic *dl_add(DiagList *dl, Severity sev, Phase ph, const char *code,
                   const char *fmt, ...);
int         dl_error_count(const DiagList *dl);
int         dl_warning_count(const DiagList *dl);

void diag_primary(Diagnostic *d, Span span, const char *label);
void diag_secondary(Diagnostic *d, Span span, const char *label);
void diag_help(Diagnostic *d, const char *fmt, ...);
void diag_note(Diagnostic *d, const char *fmt, ...);
void diag_trace_add(Diagnostic *d, const char *func, const char *file, int line, int col);
/* key 原样输出，json_value 必须是合法 JSON 片段（数字/字符串/true/false/null） */
void diag_extra(Diagnostic *d, const char *key, const char *json_value);

/* ---- 源码缓存 ---- */
typedef struct SourceSet SourceSet;

SourceSet  *ss_new(void);
void        ss_free(SourceSet *ss);
/* 登记一份源码；返回驻留后的路径字符串（供 Span 使用）。失败返回 NULL。 */
const char *ss_add(SourceSet *ss, const char *path, const char *text, size_t len);
const char *ss_text(SourceSet *ss, const char *path);   /* 未登记返回 NULL */
void        ss_set_root(SourceSet *ss, const char *root);
const char *ss_root(SourceSet *ss);
size_t      ss_count(const SourceSet *ss);

/* ---- 渲染 ---- */
typedef struct RenderOpts {
    bool        color;        /* 已根据 --color/NO_COLOR/TTY 决定 */
    bool        json;         /* JSONL 输出到 out */
    bool        no_warn;      /* 隐藏警告并打印"已隐藏 N 条" */
    bool        trace;        /* 运行期帧附带局部变量 */
    int         max_errors;   /* <=0 用默认 20 */
    const char *source_root;
    SourceSet  *sources;
} RenderOpts;

/* 渲染全部诊断到 out（通常 stderr）。返回实际渲染的诊断条数。
 * 超过 max_errors 时追加 SIU-E0404 汇总（含真实总数）。 */
int  diag_render_all(const DiagList *dl, const RenderOpts *ro, FILE *out);
/* 只渲染一条（供单元测试/包装器使用） */
void diag_render_one(const Diagnostic *d, const RenderOpts *ro, FILE *out);

/* 常用颜色常量（仅在 ro->color 为 true 时使用） */
#define SIU_C_RESET   "\x1b[0m"
#define SIU_C_ERROR   "\x1b[1;31m"
#define SIU_C_WARN    "\x1b[1;33m"
#define SIU_C_GUTTER  "\x1b[1;34m"
#define SIU_C_HELP    "\x1b[1;32m"
#define SIU_C_NOTE    "\x1b[1;36m"

#endif /* SIU_DIAG_H */
