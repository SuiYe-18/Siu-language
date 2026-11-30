/* Siu 平台抽象层（PAL）—— docs/08 §6
 *
 * 本头文件是对外平台接口的唯一事实来源。业务代码（mod_*.c、main.c）不得直接
 * 调 Win32 / POSIX API，必须走 plat_*。
 *
 * 约定：
 *  - 所有路径参数为 UTF-8（以 NUL 结尾）；Windows 内部由实现转 wide。
 *  - 所有出参字符串由调用方用 siu_free() 释放（见 src/common.h）。
 *  - 返回值：0 = 成功；-1 = 失败（细节用 plat_last_error_utf8() 取）。
 *  - 失败时调用方按函数注释里"错误映射"标注的错误码抛 Diag。
 *  - 本头文件自包含，不 include src/ 下任何冻结头。
 */
#ifndef SIU_PLATFORM_H
#define SIU_PLATFORM_H

#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 不透明文件句柄；由 plat_open_read/write 返回，plat_close 释放 */
typedef struct PlatFile PlatFile;

/* ------------------------------------------------------------------ */
/* 文件 I/O                                                           */
/* ------------------------------------------------------------------ */

/* 只读打开。
 * 错误映射：
 *  - 路径不存在 → 调用方抛 SIU-E0601
 *  - 其它（权限/IO）→ 调用方抛 SIU-E0602
 */
int plat_open_read(const char *path_utf8, PlatFile **out);

/* 写打开（truncate）；append=true 则追加。
 * 错误映射：SIU-E0603（创建/写入失败）
 */
int plat_open_write(const char *path_utf8, bool append, PlatFile **out);

int plat_close(PlatFile *f);

/* 读满 n 字节；短读/EOF 视为失败。
 * 错误映射：SIU-E0602
 */
int plat_read_exact(PlatFile *f, void *buf, size_t n);

/* 写满 n 字节；失败立即返回。
 * 错误映射：SIU-E0603
 */
int plat_write_all(PlatFile *f, const void *buf, size_t n);

/* 一次性读全文到 *out（NUL 结尾，多出一个 '\0'）；*out_len 不含末尾 NUL。
 * 错误映射：
 *  - 不存在 → SIU-E0601
 *  - 其它 → SIU-E0602
 *  - 内存不足 → SIU-E9000
 */
int plat_read_all(const char *path_utf8, char **out, size_t *out_len);

/* ------------------------------------------------------------------ */
/* 文件系统元数据                                                     */
/* ------------------------------------------------------------------ */

/* 取文件大小（字节）。
 * 错误映射：
 *  - 不存在 → SIU-E0601
 *  - 是目录 / 路径非法 / 权限 → SIU-E0604
 */
int plat_stat_size(const char *path_utf8, int64_t *out_size);

/* 判断是否为目录。不存在时 *out=false 且返回 0（不报错）。
 * 错误映射：其它异常 → SIU-E0604
 */
int plat_is_dir(const char *path_utf8, bool *out);

/* 路径分隔符：Windows '\\'，POSIX '/'。 */
char plat_path_sep(void);

/* 规范化路径（纯词法，不访问磁盘）：
 *  - 合并重复分隔符
 *  - 解析 "." 与 ".."
 *  - 去掉末尾分隔符（根除外）
 *  - Windows 下统一为反斜杠；POSIX 下正斜杠
 * 写入 buf；返回 snprintf 风格的写入长度（不含 NUL）；截断返回 -1。
 * 错误映射：参数非法 → SIU-E0515；规范化后越界 → SIU-E0604。
 */
int plat_norm_path(const char *path_utf8, char *buf, size_t cap);

/* ------------------------------------------------------------------ */
/* 时间                                                               */
/* ------------------------------------------------------------------ */

/* 写 "YYYY-MM-DDTHH:MM:SSZ"（UTC，含 NUL）；buf 至少 21 字节。
 * 错误映射：失败 → SIU-E9000
 */
int plat_now_utc_iso(char *buf, size_t cap);

/* 单调毫秒（自进程启动起，不受系统时间回拨影响）。
 * 永不失败；若平台不支持则返回 GetTickCount 级别近似（Windows 保证存在）。
 */
int64_t plat_monotonic_ms(void);

/* ------------------------------------------------------------------ */
/* 进程                                                               */
/* ------------------------------------------------------------------ */

int64_t plat_pid(void);

/* 静态字符串："windows" / "linux" / ... */
const char *plat_platform_name(void);

/* 静态字符串："x86_64" / "arm64" / "x86" / "unknown" */
const char *plat_arch_name(void);

/* 运行命令并捕获 stdout/stderr/退出码。
 * Windows: cmd /c <cmd>；POSIX: /bin/sh -c <cmd>。
 *
 * 成功启动（包括子进程非零退出）返回 0；out_stdout 与 out_stderr 由调用方 siu_free，
 * 至少为空串 ""；*out_code 为子进程退出码（0..255）。
 * 启动失败也返回 0（与 os.run 语义一致）：*out_code=-1，*out_error 填可读原因。
 * 内存不足返回 -1。
 *
 * 错误映射：业务层（os.run）不抛错，靠 *out_code / *out_error 表达；
 * 仅内存不足 → SIU-E9000。
 */
int plat_run_capture(const char *cmd,
                     char **out_stdout, char **out_stderr,
                     int64_t *out_code, char **out_error);

/* ------------------------------------------------------------------ */
/* 环境变量                                                           */
/* ------------------------------------------------------------------ */

/* 取环境变量。不存在 → *out=NULL 且返回 0。
 * 错误映射：其它异常 → SIU-E0604；内存不足 → SIU-E9000。
 */
int plat_env_get(const char *name, char **out);

/* 设置环境变量。
 * 错误映射：失败 → SIU-E0604；name/value 非法 → SIU-E0515。
 */
int plat_env_set(const char *name, const char *value);

/* 是否存在；不存在返回 false，不报错。 */
bool plat_env_has(const char *name);

/* ------------------------------------------------------------------ */
/* stdio                                                              */
/* ------------------------------------------------------------------ */

/* 返回进程级 stdout/stderr（Windows 下已 SetConsoleOutputCP(CP_UTF8)）。 */
FILE *plat_get_stdout(void);
FILE *plat_get_stderr(void);

/* ------------------------------------------------------------------ */
/* argv                                                               */
/* ------------------------------------------------------------------ */

/* 保存 main(argv) 的副本（UTF-8）。Windows 实现需把 GetCommandLineW 转 UTF-8。 */
int plat_set_argv(int argc, char **argv);
int  plat_argc(void);
const char *plat_argv(int i);   /* 越界返回 "" */

/* ------------------------------------------------------------------ */
/* 错误文本                                                           */
/* ------------------------------------------------------------------ */

/* 取最近一次 plat_* 失败的 UTF-8 可读错误文本，写入 buf（NUL 结尾）。
 * 永不失败；无错误时写空串。
 */
void plat_last_error_utf8(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SIU_PLATFORM_H */
