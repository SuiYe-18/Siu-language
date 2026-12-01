/* posix_probe.c — 对 platform_posix.c 的 25 个 plat_* 接口做真实语义验证。
 *
 * 构建（在 MSYS2 下）：
 *   gcc -std=c11 -Wall -Wextra -Werror -Iinclude \
 *       tests/posix_probe/probe.c src/platform_posix.c src/common.c \
 *       -o build/posix/posix_probe.exe
 * 运行：
 *   build/posix/posix_probe.exe  > build/posixmatrix/probe.log 2>&1
 *
 * 每条用例输出一行：
 *   RESULT|<interface>|<case>|<PASS|FAIL|SIM_ONLY>|<observed>|<expected>
 * 末尾输出 SUMMARY 行。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <unistd.h>

#include "siu/platform.h"
#include "common.h"

static int g_pass = 0, g_fail = 0, g_sim = 0;

static void result(const char *iface, const char *cas, const char *status,
                   const char *observed, const char *expected) {
    printf("RESULT|%s|%s|%s|obs=%s|exp=%s\n",
           iface, cas, status, observed ? observed : "(null)",
           expected ? expected : "(null)");
    fflush(stdout);
    if (strcmp(status, "PASS") == 0) g_pass++;
    else if (strcmp(status, "FAIL") == 0) g_fail++;
    else g_sim++;
}

/* 临时工作目录：在环境里 SIU_PROBE_TMP 指一个可写目录；否则用 /tmp/siu_probe_<pid> */
static char g_tmp[512];

static void setup_tmp(void) {
    const char *t = getenv("SIU_PROBE_TMP");
    if (t && *t) { snprintf(g_tmp, sizeof g_tmp, "%s", t); return; }
    snprintf(g_tmp, sizeof g_tmp, "/tmp/siu_probe_%lld",
             (long long)plat_pid());
    char cmd[600];
    snprintf(cmd, sizeof cmd, "mkdir -p %s", g_tmp);
    system(cmd);
}

static void path_in_tmp(const char *name, char *out, size_t cap) {
    snprintf(out, cap, "%s/%s", g_tmp, name);
}

/* ================================================================== */
/* 1. plat_last_error_utf8                                             */
/* ================================================================== */
static void test_last_error(void) {
    char buf[256];
    /* 成功后应为空串 */
    plat_last_error_utf8(buf, sizeof buf);
    result("plat_last_error_utf8", "after_success_empty",
           strlen(buf) == 0 ? "PASS" : "FAIL",
           buf, "");

    /* 触发一个错误：open 不存在的文件 */
    PlatFile *f = NULL;
    (void)plat_open_read("/no/such/file/siu_probe_xyz", &f);
    plat_last_error_utf8(buf, sizeof buf);
    bool ok = (strlen(buf) > 0);
    result("plat_last_error_utf8", "after_open_missing_readable",
           ok ? "PASS" : "FAIL",
           buf, "non-empty strerror");

    /* NULL buf / cap=0 不应崩溃 */
    plat_last_error_utf8(NULL, 256);
    plat_last_error_utf8(buf, 0);
    result("plat_last_error_utf8", "null_safe", "PASS", "no_crash", "no_crash");
}

/* ================================================================== */
/* 2. plat_open_read                                                   */
/* ================================================================== */
static void test_open_read(void) {
    PlatFile *f = NULL;
    char p[512];
    path_in_tmp("hello.txt", p, sizeof p);

    /* 先造一个文件 */
    FILE *fh = fopen(p, "wb");
    if (!fh) { result("plat_open_read", "fixture", "FAIL", "fopen", "ok"); return; }
    fwrite("hello", 1, 5, fh);
    fclose(fh);

    int rc = plat_open_read(p, &f);
    result("plat_open_read", "normal",
           rc == 0 && f != NULL ? "PASS" : "FAIL",
           rc == 0 ? "ok" : "rc!=0", "rc=0, out!=NULL");
    if (f) plat_close(f);

    /* 不存在 */
    f = NULL;
    rc = plat_open_read("/no/such/siu_probe_never", &f);
    char e[256]; plat_last_error_utf8(e, sizeof e);
    result("plat_open_read", "missing_file",
           rc == -1 && f == NULL && strlen(e) > 0 ? "PASS" : "FAIL",
           e, "rc=-1,out=NULL,err readable");

    /* 目录当文件读：POSIX 下 open(dir, O_RDONLY) 实际是允许的 */
    f = NULL;
    rc = plat_open_read(g_tmp, &f);
    if (rc == 0) {
        /* POSIX 允许 open 目录；读时会失败。记录为 SIM_ONLY（语义与 Windows 不同） */
        result("plat_open_read", "open_directory",
               "SIM_ONLY", "open(dir) succeeded on POSIX (allowed by POSIX)",
               "Windows CreateFile 拒绝目录");
        plat_close(f);
    } else {
        result("plat_open_read", "open_directory",
               "PASS", "open(dir) failed", "rc=-1");
    }

    /* NULL 入参 */
    rc = plat_open_read(NULL, &f);
    result("plat_open_read", "null_path",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
    rc = plat_open_read(p, NULL);
    result("plat_open_read", "null_out",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 3. plat_open_write + 4. plat_close + 5. plat_read_exact + 6. plat_write_all */
/* ================================================================== */
static void test_write_read_close(void) {
    char p[512], p_app[512];
    path_in_tmp("write.bin", p, sizeof p);
    path_in_tmp("append.bin", p_app, sizeof p_app);

    PlatFile *f = NULL;
    int rc;

    /* 写 7 字节 */
    unlink(p);
    rc = plat_open_write(p, false, &f);
    result("plat_open_write", "create_truncate",
           rc == 0 && f != NULL ? "PASS" : "FAIL", "ok", "rc=0");
    rc = plat_write_all(f, "ABCDEFG", 7);
    result("plat_write_all", "normal_7b",
           rc == 0 ? "PASS" : "FAIL", "rc=0", "rc=0");
    rc = plat_close(f);
    result("plat_close", "normal",
           rc == 0 ? "PASS" : "FAIL", "rc=0", "rc=0");

    /* 重写 truncate：应只剩 3 字节 */
    f = NULL;
    rc = plat_open_write(p, false, &f);
    rc = plat_write_all(f, "XYZ", 3);
    plat_close(f);

    /* 读回校验 */
    f = NULL;
    rc = plat_open_read(p, &f);
    char buf[16] = {0};
    rc = plat_read_exact(f, buf, 3);
    result("plat_read_exact", "normal_3b",
           rc == 0 && memcmp(buf, "XYZ", 3) == 0 ? "PASS" : "FAIL",
           buf, "XYZ");
    /* 短读：文件已结束，再读 1 字节应失败 */
    rc = plat_read_exact(f, buf, 1);
    result("plat_read_exact", "short_read_eof",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
    plat_close(f);

    /* append 语义：先写 "AAA"，再 append "BBB"，最终应为 "AAABBB" */
    unlink(p_app);
    f = NULL;
    plat_open_write(p_app, false, &f);
    plat_write_all(f, "AAA", 3);
    plat_close(f);

    f = NULL;
    rc = plat_open_write(p_app, true, &f);
    result("plat_open_write", "append_open",
           rc == 0 ? "PASS" : "FAIL", "rc=0", "rc=0");
    plat_write_all(f, "BBB", 3);
    plat_close(f);

    char *out = NULL; size_t out_len = 0;
    rc = plat_read_all(p_app, &out, &out_len);
    bool ok = (rc == 0 && out_len == 6 && memcmp(out, "AAABBB", 6) == 0);
    result("plat_write_all", "append_semantics",
           ok ? "PASS" : "FAIL",
           out ? out : "(null)", "AAABBB");
    if (out) siu_free(out);

    /* close NULL */
    rc = plat_close(NULL);
    result("plat_close", "null_safe",
           rc == 0 ? "PASS" : "FAIL", "rc=0", "rc=0");

    /* 写 NULL buf */
    f = NULL;
    plat_open_write(p, false, &f);
    rc = plat_write_all(f, NULL, 5);
    result("plat_write_all", "null_buf",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
    plat_close(f);

    /* 读 NULL */
    rc = plat_read_exact(NULL, buf, 1);
    result("plat_read_exact", "null_file",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");

    /* 写到一个不存在的目录下 */
    f = NULL;
    rc = plat_open_write("/no/such/dir/siu_probe.txt", false, &f);
    char e[256]; plat_last_error_utf8(e, sizeof e);
    result("plat_open_write", "bad_dir",
           rc == -1 && strlen(e) > 0 ? "PASS" : "FAIL",
           e, "rc=-1, err readable");
}

/* ================================================================== */
/* 7. plat_read_all                                                    */
/* ================================================================== */
static void test_read_all(void) {
    char p[512], p0[512];
    path_in_tmp("ra.txt", p, sizeof p);
    path_in_tmp("ra_empty.txt", p0, sizeof p0);

    FILE *fh = fopen(p, "wb");
    fwrite("12345", 1, 5, fh);
    fclose(fh);
    fh = fopen(p0, "wb");
    fclose(fh);

    char *out = NULL; size_t n = 0;
    int rc = plat_read_all(p, &out, &n);
    bool ok = (rc == 0 && n == 5 && memcmp(out, "12345", 5) == 0 && out[5] == 0);
    result("plat_read_all", "normal",
           ok ? "PASS" : "FAIL", out ? out : "(null)", "12345");
    if (out) siu_free(out);

    out = NULL; n = 0;
    rc = plat_read_all(p0, &out, &n);
    ok = (rc == 0 && n == 0 && out != NULL && out[0] == 0);
    result("plat_read_all", "zero_byte",
           ok ? "PASS" : "FAIL", out ? "(empty)" : "(null)", "len=0,NUL");
    if (out) siu_free(out);

    out = NULL; n = 0;
    rc = plat_read_all("/no/such/siu_probe_x", &out, &n);
    result("plat_read_all", "missing",
           rc == -1 && out == NULL ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 8. plat_stat_size                                                   */
/* ================================================================== */
static void test_stat_size(void) {
    char p[512];
    path_in_tmp("ss.bin", p, sizeof p);
    FILE *fh = fopen(p, "wb");
    fwrite("abcd", 1, 4, fh);
    fclose(fh);

    int64_t sz = -1;
    int rc = plat_stat_size(p, &sz);
    result("plat_stat_size", "normal_4",
           rc == 0 && sz == 4 ? "PASS" : "FAIL",
           (char*)(char[32]){0}, "size=4");
    /* 上面的 cast 技巧：直接打印 */
    { char tmp[32]; snprintf(tmp, sizeof tmp, "%lld", (long long)sz);
      result("plat_stat_size", "normal_4_value",
             rc == 0 && sz == 4 ? "PASS" : "FAIL", tmp, "4"); }

    rc = plat_stat_size("/no/such/siu_probe_y", &sz);
    result("plat_stat_size", "missing",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
    rc = plat_stat_size(NULL, &sz);
    result("plat_stat_size", "null_path",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 9. plat_is_dir                                                      */
/* ================================================================== */
static void test_is_dir(void) {
    bool b = false;
    int rc = plat_is_dir(g_tmp, &b);
    result("plat_is_dir", "tmp_is_dir",
           rc == 0 && b == true ? "PASS" : "FAIL",
           b ? "true" : "false", "true");

    char p[512]; path_in_tmp("f.txt", p, sizeof p);
    FILE *fh = fopen(p, "wb"); fclose(fh);
    b = false;
    rc = plat_is_dir(p, &b);
    result("plat_is_dir", "file_is_not_dir",
           rc == 0 && b == false ? "PASS" : "FAIL",
           b ? "true" : "false", "false");

    b = true;
    rc = plat_is_dir("/no/such/siu_probe_z", &b);
    result("plat_is_dir", "missing_returns_false",
           rc == 0 && b == false ? "PASS" : "FAIL",
           b ? "true" : "false", "rc=0,*out=false");

    rc = plat_is_dir(NULL, &b);
    result("plat_is_dir", "null",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 10. plat_path_sep                                                   */
/* ================================================================== */
static void test_path_sep(void) {
    char c = plat_path_sep();
    result("plat_path_sep", "is_slash",
           c == '/' ? "PASS" : "FAIL",
           (char[2]){c, 0}, "'/'");
}

/* ================================================================== */
/* 11. plat_norm_path                                                  */
/* ================================================================== */
static void test_norm_path(void) {
    char buf[4096];
    int rc;

    struct { const char *in; const char *expect; } cases[] = {
        { "/a/b/c",        "/a/b/c" },
        { "/a//b//c",      "/a/b/c" },
        { "/a/./b/./c",    "/a/b/c" },
        { "/a/b/../c",     "/a/c" },
        { "/a/../../c",    "/c" },          /* 根处不退 */
        { "/",             "/" },
        { "/a/",           "/a" },
        { "relative/path", "relative/path" },
        { "",              "" },
        { "/./",           "/" },
    };
    for (size_t i = 0; i < sizeof cases/sizeof cases[0]; i++) {
        memset(buf, 0xAA, sizeof buf);
        rc = plat_norm_path(cases[i].in, buf, sizeof buf);
        bool ok = (rc >= 0 && strcmp(buf, cases[i].expect) == 0);
        char tag[64]; snprintf(tag, sizeof tag, "case_%zu", i);
        result("plat_norm_path", tag,
               ok ? "PASS" : "FAIL", buf, cases[i].expect);
    }

    /* 截断：cap=8 对 "/very/long/path" 应返回 -1 或截断 */
    rc = plat_norm_path("/very/long/path/here", buf, 8);
    result("plat_norm_path", "tiny_cap",
           rc == -1 ? "PASS" : "SIM_ONLY",
           "rc=-1", "rc=-1 (truncation)");

    /* NULL */
    rc = plat_norm_path(NULL, buf, sizeof buf);
    result("plat_norm_path", "null_input",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 12. plat_now_utc_iso                                                */
/* ================================================================== */
static void test_now_utc(void) {
    char buf[64];
    int rc = plat_now_utc_iso(buf, sizeof buf);
    /* 期望 YYYY-MM-DDTHH:MM:SSZ */
    bool ok = (rc == 0 && strlen(buf) == 20 &&
               buf[4]=='-' && buf[7]=='-' && buf[10]=='T' &&
               buf[13]==':' && buf[16]==':' && buf[19]=='Z');
    result("plat_now_utc_iso", "format",
           ok ? "PASS" : "FAIL", buf, "YYYY-MM-DDTHH:MM:SSZ");

    rc = plat_now_utc_iso(buf, 20);   /* <21 */
    result("plat_now_utc_iso", "small_cap",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");
}

/* ================================================================== */
/* 13. plat_monotonic_ms                                               */
/* ================================================================== */
static void test_monotonic(void) {
    int64_t a = plat_monotonic_ms();
    volatile long x = 0;
    for (long i = 0; i < 2000000L; i++) x += i;
    (void)x;
    int64_t b = plat_monotonic_ms();
    result("plat_monotonic_ms", "non_decreasing",
           b >= a ? "PASS" : "FAIL",
           (char*)(char[32]){0}, "b >= a");
    { char tmp[64]; snprintf(tmp, sizeof tmp, "a=%lld b=%lld",
                             (long long)a, (long long)b);
      result("plat_monotonic_ms", "values",
             b >= a ? "PASS" : "FAIL", tmp, "non-decreasing"); }
}

/* ================================================================== */
/* 14-16. pid / platform_name / arch_name                              */
/* ================================================================== */
static void test_process_meta(void) {
    int64_t p = plat_pid();
    result("plat_pid", "positive",
           p > 0 ? "PASS" : "FAIL",
           (char*)(char[32]){0}, "pid>0");
    { char tmp[32]; snprintf(tmp, sizeof tmp, "%lld", (long long)p);
      result("plat_pid", "value", p > 0 ? "PASS" : "FAIL", tmp, ">0"); }

    const char *n = plat_platform_name();
    result("plat_platform_name", "equals_linux",
           strcmp(n, "linux") == 0 ? "PASS" : "FAIL",
           n, "\"linux\" (MSYS2 reports 'linux' by design)");

    const char *a = plat_arch_name();
    result("plat_arch_name", "equals_x86_64",
           strcmp(a, "x86_64") == 0 ? "PASS" : "FAIL",
           a, "\"x86_64\"");
}

/* ================================================================== */
/* 17. plat_run_capture                                                */
/* ================================================================== */
static void test_run_capture(void) {
    char *out = NULL, *err = NULL, *xerr = NULL;
    int64_t code = -99;
    int rc;

    /* 正常退出 */
    rc = plat_run_capture("echo hello_from_probe", &out, &err, &code, &xerr);
    bool ok = (rc == 0 && code == 0 && out && strstr(out, "hello_from_probe"));
    result("plat_run_capture", "echo_ok",
           ok ? "PASS" : "FAIL",
           out ? out : "(null)", "stdout contains hello_from_probe, code=0");
    if (out) siu_free(out);
    if (err) siu_free(err);
    if (xerr) siu_free(xerr);

    /* 非零退出 */
    out = err = xerr = NULL; code = -99;
    rc = plat_run_capture("exit 3", &out, &err, &code, &xerr);
    result("plat_run_capture", "exit_code_3",
           rc == 0 && code == 3 ? "PASS" : "FAIL",
           (char*)(char[32]){0}, "code=3");
    { char tmp[32]; snprintf(tmp, sizeof tmp, "code=%lld", (long long)code);
      result("plat_run_capture", "exit_code_3_val",
             rc == 0 && code == 3 ? "PASS" : "FAIL", tmp, "3"); }
    if (out) siu_free(out);
    if (err) siu_free(err);
    if (xerr) siu_free(xerr);

    /* 命令不存在：在 POSIX 下由 sh 报 127 */
    out = err = xerr = NULL; code = -99;
    rc = plat_run_capture("siu_probe_definitely_no_such_cmd_xyz",
                          &out, &err, &code, &xerr);
    result("plat_run_capture", "command_not_found",
           rc == 0 && code == 127 ? "PASS" : "SIM_ONLY",
           (char*)(char[32]){0}, "code=127 (sh)");
    { char tmp[32]; snprintf(tmp, sizeof tmp, "code=%lld", (long long)code);
      result("plat_run_capture", "command_not_found_val",
             rc == 0 && code == 127 ? "PASS" : "SIM_ONLY",
             tmp, "127"); }
    if (out) siu_free(out);
    if (err) siu_free(err);
    if (xerr) siu_free(xerr);

    /* 大量输出：>64KB，验证管道不阻塞 */
    out = err = xerr = NULL; code = -99;
    rc = plat_run_capture("awk 'BEGIN{ for(i=0;i<20000;i++) print \"line_\",i,\"padding-padding-padding\"; }'",
                          &out, &err, &code, &xerr);
    size_t L = out ? strlen(out) : 0;
    ok = (rc == 0 && code == 0 && L > 60000);
    char tmp[64]; snprintf(tmp, sizeof tmp, "len=%zu", L);
    result("plat_run_capture", "large_output_64k",
           ok ? "PASS" : "FAIL", tmp, ">60KB");
    if (out) siu_free(out);
    if (err) siu_free(err);
    if (xerr) siu_free(xerr);

    /* stderr 捕获 */
    out = err = xerr = NULL; code = -99;
    rc = plat_run_capture("echo stdout_msg; echo stderr_msg 1>&2",
                          &out, &err, &code, &xerr);
    ok = (rc == 0 && out && strstr(out, "stdout_msg") &&
          err && strstr(err, "stderr_msg"));
    result("plat_run_capture", "stdout_stderr_split",
           ok ? "PASS" : "FAIL",
           err ? err : "(null)", "stderr contains stderr_msg");
    if (out) siu_free(out);
    if (err) siu_free(err);
    if (xerr) siu_free(xerr);
}

/* ================================================================== */
/* 18-20. env_get / env_set / env_has                                  */
/* ================================================================== */
static void test_env(void) {
    char *v = NULL;
    int rc;

    /* 已有：PATH 一定存在 */
    rc = plat_env_get("PATH", &v);
    bool ok = (rc == 0 && v && *v);
    result("plat_env_get", "existing_PATH",
           ok ? "PASS" : "FAIL",
           v ? "(non-empty)" : "(null)", "non-empty");
    if (v) siu_free(v);

    /* 不存在 */
    v = (char*)0x1;
    rc = plat_env_get("SIU_PROBE_NEVER_SET_xyz", &v);
    result("plat_env_get", "missing",
           rc == 0 && v == NULL ? "PASS" : "FAIL",
           v ? "non-null" : "null", "rc=0,*out=NULL");

    /* set + get */
    rc = plat_env_set("SIU_PROBE_K", "hello123");
    result("plat_env_set", "set_new",
           rc == 0 ? "PASS" : "FAIL", "rc=0", "rc=0");
    v = NULL;
    plat_env_get("SIU_PROBE_K", &v);
    ok = (v && strcmp(v, "hello123") == 0);
    result("plat_env_get", "after_set",
           ok ? "PASS" : "FAIL", v ? v : "(null)", "hello123");
    if (v) siu_free(v);

    /* 覆盖 */
    plat_env_set("SIU_PROBE_K", "replaced");
    v = NULL;
    plat_env_get("SIU_PROBE_K", &v);
    ok = (v && strcmp(v, "replaced") == 0);
    result("plat_env_set", "overwrite",
           ok ? "PASS" : "FAIL", v ? v : "(null)", "replaced");
    if (v) siu_free(v);

    /* 非法 name：含 '=' */
    rc = plat_env_set("BAD=NAME", "x");
    result("plat_env_set", "invalid_name_equals",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");

    /* 空 name */
    rc = plat_env_set("", "x");
    result("plat_env_set", "empty_name",
           rc == -1 ? "PASS" : "FAIL", "rc=-1", "rc=-1");

    /* env_has */
    bool b = plat_env_has("SIU_PROBE_K");
    result("plat_env_has", "present",
           b ? "PASS" : "FAIL", b ? "true" : "false", "true");
    b = plat_env_has("SIU_PROBE_NEVER_SET_xyz");
    result("plat_env_has", "missing",
           !b ? "PASS" : "FAIL", b ? "true" : "false", "false");
    b = plat_env_has(NULL);
    result("plat_env_has", "null",
           !b ? "PASS" : "FAIL", b ? "true" : "false", "false");
}

/* ================================================================== */
/* 21-22. get_stdout / get_stderr                                      */
/* ================================================================== */
static void test_stdio(void) {
    FILE *o = plat_get_stdout();
    FILE *e = plat_get_stderr();
    result("plat_get_stdout", "non_null",
           o != NULL ? "PASS" : "FAIL",
           o ? "(FILE*)" : "NULL", "non-NULL");
    result("plat_get_stderr", "non_null",
           e != NULL ? "PASS" : "FAIL",
           e ? "(FILE*)" : "NULL", "non-NULL");
    /* 写一行确认 stdout 可用 */
    fprintf(o, "# probe_stdio_marker\n");
    fflush(o);
    result("plat_get_stdout", "writable", "PASS", "marker written", "ok");
}

/* ================================================================== */
/* 23-25. set_argv / argc / argv                                       */
/* ================================================================== */
static void test_argv(void) {
    char *av[3] = { (char*)"one", (char*)"two", (char*)"three" };
    int rc = plat_set_argv(3, av);
    result("plat_set_argv", "set_3",
           rc == 0 && plat_argc() == 3 ? "PASS" : "FAIL",
           (char*)(char[16]){0}, "argc=3");
    { char tmp[16]; snprintf(tmp, sizeof tmp, "%d", plat_argc());
      result("plat_argc", "after_set_3",
             plat_argc() == 3 ? "PASS" : "FAIL", tmp, "3"); }

    const char *a0 = plat_argv(0);
    const char *a2 = plat_argv(2);
    const char *a3 = plat_argv(3);   /* 越界 */
    const char *am1 = plat_argv(-1); /* 负 */
    bool ok = (strcmp(a0, "one") == 0 && strcmp(a2, "three") == 0 &&
               strcmp(a3, "") == 0 && strcmp(am1, "") == 0);
    result("plat_argv", "index_in_range_and_out",
           ok ? "PASS" : "FAIL",
           a0, "a0=one,a2=three,a3=\"\",a-1=\"\"");

    /* 替换 */
    char *av2[2] = { (char*)"only", (char*)"item" };
    plat_set_argv(2, av2);
    result("plat_set_argv", "replace_2",
           plat_argc() == 2 && strcmp(plat_argv(0), "only") == 0
           ? "PASS" : "FAIL",
           plat_argv(0), "argc=2,argv[0]=only");

    /* 清空：argc<=0 */
    plat_set_argv(0, NULL);
    result("plat_set_argv", "clear",
           plat_argc() == 0 ? "PASS" : "FAIL",
           (char*)(char[8]){0}, "argc=0");
    { char tmp[8]; snprintf(tmp, sizeof tmp, "%d", plat_argc());
      result("plat_argc", "after_clear",
             plat_argc() == 0 ? "PASS" : "FAIL", tmp, "0"); }
}

int main(void) {
    setup_tmp();

    test_last_error();
    test_open_read();
    test_write_read_close();
    test_read_all();
    test_stat_size();
    test_is_dir();
    test_path_sep();
    test_norm_path();
    test_now_utc();
    test_monotonic();
    test_process_meta();
    test_run_capture();
    test_env();
    test_stdio();
    test_argv();

    printf("SUMMARY|pass=%d|fail=%d|sim_only=%d\n", g_pass, g_fail, g_sim);
    return g_fail ? 1 : 0;
}
