/* Siu platform abstraction layer (PAL) - docs/08 §6
 *
 * This header is the single source of truth for the public platform interface.
 * Application code (mod_*.c, main.c) must not call Win32 / POSIX APIs directly; it must go through plat_*.
 *
 * Conventions:
 *  - All path arguments are UTF-8 (NUL-terminated); on Windows the implementation converts them to wide internally.
 *  - All out-parameter strings are freed by the caller with siu_free() (see src/common.h).
 *  - Return value: 0 = success; -1 = failure (details retrieved with plat_last_error_utf8()).
 *  - On failure, the caller raises a Diag with the error code marked under "error mapping" in the function comment.
 *  - This header is self-contained; it does not include any frozen header under src/.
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

/* Opaque file handle; returned by plat_open_read/write and released by plat_close */
typedef struct PlatFile PlatFile;

/* ------------------------------------------------------------------ */
/* File I/O                                                            */
/* ------------------------------------------------------------------ */

/* Open read-only.
 * Error mapping:
 *  - Path does not exist -> caller raises SIU-E0601
 *  - Other (permission/IO) -> caller raises SIU-E0602
 */
int plat_open_read(const char *path_utf8, PlatFile **out);

/* Open for writing (truncate); append=true appends instead.
 * Error mapping: SIU-E0603 (create/write failed)
 */
int plat_open_write(const char *path_utf8, bool append, PlatFile **out);

int plat_close(PlatFile *f);

/* Read exactly n bytes; a short read/EOF is treated as failure.
 * Error mapping: SIU-E0602
 */
int plat_read_exact(PlatFile *f, void *buf, size_t n);

/* Write exactly n bytes; return immediately on failure.
 * Error mapping: SIU-E0603
 */
int plat_write_all(PlatFile *f, const void *buf, size_t n);

/* Read the entire file into *out in one pass (NUL-terminated, one extra '\0'); *out_len excludes the trailing NUL.
 * Error mapping:
 *  - Does not exist -> SIU-E0601
 *  - Other -> SIU-E0602
 *  - Out of memory -> SIU-E9000
 */
int plat_read_all(const char *path_utf8, char **out, size_t *out_len);

/* ------------------------------------------------------------------ */
/* Filesystem metadata                                                 */
/* ------------------------------------------------------------------ */

/* Get the file size in bytes.
 * Error mapping:
 *  - Does not exist -> SIU-E0601
 *  - Is a directory / invalid path / permission -> SIU-E0604
 */
int plat_stat_size(const char *path_utf8, int64_t *out_size);

/* Check whether it is a directory. If it does not exist, *out=false and returns 0 (no error).
 * Error mapping: other anomalies -> SIU-E0604
 */
int plat_is_dir(const char *path_utf8, bool *out);

/* Path separator: '\\' on Windows, '/' on POSIX. */
char plat_path_sep(void);

/* Normalize the path (purely lexical, no disk access):
 *  - Merge duplicate separators
 *  - Resolve "." and ".."
 *  - Strip trailing separator (root excluded)
 *  - On Windows, unify to backslashes; on POSIX, forward slashes
 * Writes to buf; returns the snprintf-style written length (excluding NUL); returns -1 on truncation.
 * Error mapping: invalid argument -> SIU-E0515; out of range after normalization -> SIU-E0604.
 */
int plat_norm_path(const char *path_utf8, char *buf, size_t cap);

/* ------------------------------------------------------------------ */
/* Time                                                                */
/* ------------------------------------------------------------------ */

/* Write "YYYY-MM-DDTHH:MM:SSZ" (UTC, NUL-terminated); buf is at least 21 bytes.
 * Error mapping: failure -> SIU-E9000
 */
int plat_now_utc_iso(char *buf, size_t cap);

/* Monotonic milliseconds (since process start, unaffected by system time going backwards).
 * Never fails; if the platform does not support it, returns a GetTickCount-level approximation (guaranteed to exist on Windows).
 */
int64_t plat_monotonic_ms(void);

/* ------------------------------------------------------------------ */
/* Process                                                             */
/* ------------------------------------------------------------------ */

int64_t plat_pid(void);

/* Static string: "windows" / "linux" / ... */
const char *plat_platform_name(void);

/* Static string: "x86_64" / "arm64" / "x86" / "unknown" */
const char *plat_arch_name(void);

/* Run a command and capture stdout/stderr/exit code.
 * Windows: cmd /c <cmd>; POSIX: /bin/sh -c <cmd>.
 *
 * A successful launch (including a nonzero child exit) returns 0; out_stdout and out_stderr are siu_free'd by the caller,
 * at minimum the empty string ""; *out_code is the child exit code (0..255).
 * A launch failure also returns 0 (matching os.run semantics): *out_code=-1, *out_error filled with a readable reason.
 * Out of memory returns -1.
 *
 * Error mapping: the application layer (os.run) does not raise an error; it reports through *out_code / *out_error;
 * only out of memory -> SIU-E9000.
 */
int plat_run_capture(const char *cmd,
                     char **out_stdout, char **out_stderr,
                     int64_t *out_code, char **out_error);

/* ------------------------------------------------------------------ */
/* Environment variables                                                */
/* ------------------------------------------------------------------ */

/* Get an environment variable. If it does not exist -> *out=NULL and returns 0.
 * Error mapping: other anomalies -> SIU-E0604; out of memory -> SIU-E9000.
 */
int plat_env_get(const char *name, char **out);

/* Set an environment variable.
 * Error mapping: failure -> SIU-E0604; invalid name/value -> SIU-E0515.
 */
int plat_env_set(const char *name, const char *value);

/* Whether it exists; returns false if absent, no error. */
bool plat_env_has(const char *name);

/* ------------------------------------------------------------------ */
/* stdio                                                              */
/* ------------------------------------------------------------------ */

/* Return the process-wide stdout/stderr (on Windows, SetConsoleOutputCP(CP_UTF8) has been applied). */
FILE *plat_get_stdout(void);
FILE *plat_get_stderr(void);

/* ------------------------------------------------------------------ */
/* argv                                                               */
/* ------------------------------------------------------------------ */

/* Save a copy of main(argv) (UTF-8). The Windows implementation converts GetCommandLineW to UTF-8. */
int plat_set_argv(int argc, char **argv);
int  plat_argc(void);
const char *plat_argv(int i);   /* out of range returns "" */

/* ------------------------------------------------------------------ */
/* Error text                                                          */
/* ------------------------------------------------------------------ */

/* Get the readable UTF-8 error text from the most recent plat_* failure, written to buf (NUL-terminated).
 * Never fails; writes an empty string when there is no error.
 */
void plat_last_error_utf8(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* SIU_PLATFORM_H */
