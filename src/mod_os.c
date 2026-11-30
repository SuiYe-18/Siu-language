/* mod_os.c — docs/04 §16，5 个函数（doc_row 129..133）
 *   129 os.exit(n)      -> never   n 必须 int 0..255；vm_signal_exit 后返回 SIU_ERR
 *   130 os.pid()        -> int     GetCurrentProcessId
 *   131 os.platform()   -> str     "windows"
 *   132 os.arch()       -> str     "x86_64"/"arm64"/...
 *   133 os.run(cmd)     -> map     cmd /c + CreateProcessW + CreatePipe；永不抛错（除类型）
 * 失败码：E0515（参数类型/取值非法）。
 * os.run 返回 {ok:bool, code:int, stdout:str, stderr:str}；启动失败额外带 error:str。
 */
#include "stdlib.h"
#include "errors.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include "siu/platform.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ========================================================================
 * os.exit / pid / platform / arch
 * ======================================================================== */
static Status fn_os_exit(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t n = 0;
    if (nat_get_int(c, 0, &n) != SIU_OK) return SIU_ERR;
    if (n < 0 || n > 255) {
        return nat_raise(c, SIU_E0515,
                         "os.exit 的退出码必须在 0..255 之间，实际是 %lld",
                         (long long)n);
    }
    vm_signal_exit(c->vm, (int)n);
    /* 返回 SIU_ERR 让 VM 立即停止；VM 不会把它当作诊断打印 */
    return SIU_ERR;
}

static Status fn_os_pid(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
#ifdef _WIN32
    nat_return(c, v_int((int64_t)GetCurrentProcessId()));
#else
    nat_return(c, v_int(plat_pid()));
#endif
    return SIU_OK;
}

static Status fn_os_platform(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
#ifdef _WIN32
    nat_return(c, v_str("windows"));
#else
    nat_return(c, v_str(plat_platform_name()));
#endif
    return SIU_OK;
}

static Status fn_os_arch(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
#ifdef _WIN32
#if defined(_M_ARM64)
    nat_return(c, v_str("arm64"));
#elif defined(_M_X64) || defined(_M_AMD64)
    nat_return(c, v_str("x86_64"));
#elif defined(_M_IX86)
    nat_return(c, v_str("x86"));
#else
    nat_return(c, v_str("unknown"));
#endif
#else
    nat_return(c, v_str(plat_arch_name()));
#endif
    return SIU_OK;
}

/* ========================================================================
 * os.run：cmd /c + CreateProcessW + CreatePipe，捕获 stdout/stderr/退出码
 * ======================================================================== */
#ifdef _WIN32
typedef struct {
    HANDLE pipe;
    char  *data;
    size_t len;
    size_t cap;
} PipeReader;

static DWORD WINAPI pipe_reader_thread(LPVOID arg) {
    PipeReader *r = (PipeReader *)arg;
    char buf[4096];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(r->pipe, buf, sizeof buf, &n, NULL)) break;
        if (n == 0) break;
        if (r->len + (size_t)n + 1 > r->cap) {
            size_t newcap = r->cap ? r->cap * 2 : 8192;
            while (newcap < r->len + (size_t)n + 1) newcap *= 2;
            char *nd = (char *)realloc(r->data, newcap);
            if (!nd) break;
            r->data = nd;
            r->cap = newcap;
        }
        memcpy(r->data + r->len, buf, n);
        r->len += n;
        r->data[r->len] = '\0';
    }
    return 0;
}

static void reader_init(PipeReader *r) {
    r->pipe = NULL; r->data = NULL; r->len = 0; r->cap = 0;
}
static void reader_free(PipeReader *r) {
    free(r->data);
    r->data = NULL; r->len = r->cap = 0;
}

/* 把多字节 UTF-8 串转 wide；调用方 free */
static wchar_t *utf8_to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static Status fn_os_run(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *cmd = NULL;
    if (nat_get_str(c, 0, &cmd) != SIU_OK) return SIU_ERR;

    Map *m = map_new();
    if (!m) return nat_raise(c, SIU_E9000, "分配 map 失败");

    /* 构造命令行：cmd /c <user> */
    wchar_t *wcmd = utf8_to_wide(cmd->data);
    if (!wcmd) {
        map_release(m);
        return nat_raise(c, SIU_E9000, "命令行转宽字符失败");
    }
    size_t prefix_len = wcslen(L"cmd /c ") + wcslen(wcmd) + 1;
    wchar_t *cmdline = (wchar_t *)malloc(sizeof(wchar_t) * prefix_len);
    if (!cmdline) {
        free(wcmd);
        map_release(m);
        return nat_raise(c, SIU_E9000, "分配缓冲区失败");
    }
    wcscpy(cmdline, L"cmd /c ");
    wcscat(cmdline, wcmd);
    free(wcmd);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE out_read = NULL, out_write = NULL;
    HANDLE err_read = NULL, err_write = NULL;
    BOOL ok = CreatePipe(&out_read, &out_write, &sa, 0) &&
              CreatePipe(&err_read, &err_write, &sa, 0);
    if (!ok) {
        free(cmdline);
        if (out_read) CloseHandle(out_read);
        if (out_write) CloseHandle(out_write);
        if (err_read) CloseHandle(err_read);
        if (err_write) CloseHandle(err_write);
        map_set(m, "ok", v_bool(false));
        map_set(m, "code", v_int(-1));
        map_set(m, "stdout", v_str(""));
        map_set(m, "stderr", v_str(""));
        char ebuf[128];
        snprintf(ebuf, sizeof ebuf, "CreatePipe 失败：GetLastError=%lu",
                 (unsigned long)GetLastError());
        map_set(m, "error", v_str(ebuf));
        nat_return(c, v_map(m));
        return SIU_OK;
    }
    /* 父进程读端不可继承 */
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL;
    si.hStdOutput = out_write;
    si.hStdError = err_write;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof pi);

    BOOL created = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE,
                                  0, NULL, NULL, &si, &pi);
    free(cmdline);

    /* 父进程立即关闭写端，让子进程退出后读端能 EOF */
    CloseHandle(out_write); out_write = NULL;
    CloseHandle(err_write); err_write = NULL;

    if (!created) {
        DWORD le = GetLastError();
        CloseHandle(out_read);
        CloseHandle(err_read);
        map_set(m, "ok", v_bool(false));
        map_set(m, "code", v_int(-1));
        map_set(m, "stdout", v_str(""));
        map_set(m, "stderr", v_str(""));
        char ebuf[160];
        snprintf(ebuf, sizeof ebuf, "CreateProcess 失败：GetLastError=%lu",
                 (unsigned long)le);
        map_set(m, "error", v_str(ebuf));
        nat_return(c, v_map(m));
        return SIU_OK;
    }

    /* 两个读线程避免死锁（子进程塞满 stderr 管道时不能阻塞在 stdout） */
    PipeReader ro, re;
    reader_init(&ro); ro.pipe = out_read;
    reader_init(&re); re.pipe = err_read;
    HANDLE threads[2];
    threads[0] = CreateThread(NULL, 0, pipe_reader_thread, &ro, 0, NULL);
    threads[1] = CreateThread(NULL, 0, pipe_reader_thread, &re, 0, NULL);
    if (threads[0] && threads[1]) {
        WaitForMultipleObjects(2, threads, TRUE, INFINITE);
    }
    if (threads[0]) CloseHandle(threads[0]);
    if (threads[1]) CloseHandle(threads[1]);
    CloseHandle(out_read);
    CloseHandle(err_read);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    /* 把捕获到的字节包成 Str（UTF-8 原样；字节序列由子进程决定） */
    Str *sout = str_new(ro.data ? ro.data : "", ro.len);
    Str *serr = str_new(re.data ? re.data : "", re.len);
    reader_free(&ro);
    reader_free(&re);
    if (!sout || !serr) {
        if (sout) free(sout);
        if (serr) free(serr);
        map_release(m);
        return nat_raise(c, SIU_E9000, "构造字符串失败");
    }

    /* docs 语义：失败靠 ok/code 显式表达，ok = (code == 0)；子进程非零退出也算跑完 */
    map_set(m, "ok", v_bool(exit_code == 0));
    map_set(m, "code", v_int((int64_t)exit_code));
    map_set(m, "stdout", v_str_owned(sout));
    map_set(m, "stderr", v_str_owned(serr));
    nat_return(c, v_map(m));
    return SIU_OK;
}
#else /* !_WIN32 — POSIX 实现：走 plat_run_capture */

static Status fn_os_run(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *cmd = NULL;
    if (nat_get_str(c, 0, &cmd) != SIU_OK) return SIU_ERR;

    Map *m = map_new();
    if (!m) return nat_raise(c, SIU_E9000, "分配 map 失败");

    char *so = NULL, *se = NULL, *serr = NULL;
    int64_t code = -1;
    int rc = plat_run_capture(cmd->data, &so, &se, &code, &serr);
    if (rc != 0) {
        map_release(m);
        return nat_raise(c, SIU_E9000, "分配 map 失败");
    }

    Str *sout = str_new(so ? so : "", so ? strlen(so) : 0);
    Str *serr_s = str_new(se ? se : "", se ? strlen(se) : 0);
    if (so) siu_free(so);
    if (se) siu_free(se);
    if (!sout || !serr_s) {
        if (sout) free(sout);
        if (serr_s) free(serr_s);
        if (serr) siu_free(serr);
        map_release(m);
        return nat_raise(c, SIU_E9000, "构造字符串失败");
    }

    map_set(m, "ok", v_bool(code == 0));
    map_set(m, "code", v_int(code));
    map_set(m, "stdout", v_str_owned(sout));
    map_set(m, "stderr", v_str_owned(serr_s));
    if (serr) map_set(m, "error", v_str(serr));
    if (serr) siu_free(serr);
    nat_return(c, v_map(m));
    return SIU_OK;
}
#endif /* _WIN32 */

static const NativeEntry entries[] = {
    { "os", "exit",     fn_os_exit,     1, 1, false,
      "exit(n) -> never",         "never", "raise:SIU-E0515", false, 129 },
    { "os", "pid",      fn_os_pid,      0, 0, false,
      "pid() -> int",             "int",   "none",            false, 130 },
    { "os", "platform", fn_os_platform, 0, 0, false,
      "platform() -> str",        "str",   "none",            false, 131 },
    { "os", "arch",     fn_os_arch,     0, 0, false,
      "arch() -> str",            "str",   "none",            false, 132 },
    { "os", "run",      fn_os_run,      1, 1, false,
      "run(cmd) -> map",          "map",   "status",          false, 133 },
};

size_t mod_os_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
