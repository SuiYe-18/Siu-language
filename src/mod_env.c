/* mod_env.c - docs/04 §13, 4 functions (doc_row 115..118)
 *   115 env.get(name)   -> str|nil   unset returns nil (contract)
 *   116 env.has(name)   -> bool
 *   117 env.args()      -> list<str>  program arguments (excluding script name), from vm_argv
 *   118 env.cwd()       -> str       unavailable -> E0604 (does not return an empty string)
 * Failure codes: E0515 (name is not a str), E0604 (cwd failed).
 */
#include "stdlib.h"
#include "errors.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdlib.h>
#include <string.h>

/* UTF-16 -> UTF-8 (same as mod_fs.c; allocated with siu_malloc, freed by the caller with siu_free) */
static char *w_to_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *u = (char *)siu_malloc((size_t)n);
    if (!u) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL);
    return u;
}

static Status fn_env_get(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *name = NULL;
    if (nat_get_str(c, 0, &name) != SIU_OK) return SIU_ERR;

    /* UTF-8 name -> UTF-16 */
    int wn = MultiByteToWideChar(CP_UTF8, 0, name->data, -1, NULL, 0);
    if (wn <= 0) { nat_return_nil(c); return SIU_OK; }
    wchar_t *wname = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)wn);
    if (!wname) return nat_raise(c, SIU_E9000, "failed to allocate buffer");
    MultiByteToWideChar(CP_UTF8, 0, name->data, -1, wname, wn);

    DWORD n = GetEnvironmentVariableW(wname, NULL, 0);
    siu_free(wname);
    if (n == 0) {
        /* Unset (including ERROR_ENVVAR_NOT_FOUND) always returns nil by contract */
        nat_return_nil(c);
        return SIU_OK;
    }
    wchar_t *wbuf = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)n);
    if (!wbuf) return nat_raise(c, SIU_E9000, "failed to allocate buffer");
    DWORD got = GetEnvironmentVariableW(wname, wbuf, n);
    if (got == 0 || got >= n) {
        siu_free(wbuf);
        nat_return_nil(c);
        return SIU_OK;
    }
    char *u8 = w_to_utf8(wbuf);
    siu_free(wbuf);
    if (!u8) return nat_raise(c, SIU_E9000, "failed to allocate buffer");
    Value v = v_str(u8);
    free(u8);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_env_has(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *name = NULL;
    if (nat_get_str(c, 0, &name) != SIU_OK) return SIU_ERR;
    int wn = MultiByteToWideChar(CP_UTF8, 0, name->data, -1, NULL, 0);
    bool has = false;
    if (wn > 0) {
        wchar_t *wname = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)wn);
        if (wname) {
            MultiByteToWideChar(CP_UTF8, 0, name->data, -1, wname, wn);
            DWORD n = GetEnvironmentVariableW(wname, NULL, 0);
            has = (n != 0);
            siu_free(wname);
        }
    }
    nat_return(c, v_bool(has));
    return SIU_OK;
}

static Status fn_env_args(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate list");
    int argc = vm_argc(c->vm);
    char **argv = vm_argv(c->vm);
    for (int i = 0; i < argc; i++) {
        Value v = v_str(argv[i] ? argv[i] : "");
        if (v.type != V_STR) {
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to construct string");
        }
        if (!list_push(out, v)) {
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to grow list");
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_env_cwd(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    DWORD n = GetCurrentDirectoryW(0, NULL);
    if (n == 0) {
        return nat_raise(c, SIU_E0604, "cannot get current working directory: GetLastError=%lu",
                         (unsigned long)GetLastError());
    }
    wchar_t *wbuf = (wchar_t *)siu_malloc(sizeof(wchar_t) * (size_t)n);
    if (!wbuf) return nat_raise(c, SIU_E9000, "failed to allocate buffer");
    DWORD got = GetCurrentDirectoryW(n, wbuf);
    if (got == 0 || got >= n) {
        siu_free(wbuf);
        return nat_raise(c, SIU_E0604, "cannot get current working directory: GetLastError=%lu",
                         (unsigned long)GetLastError());
    }
    char *u8 = w_to_utf8(wbuf);
    siu_free(wbuf);
    if (!u8) return nat_raise(c, SIU_E9000, "failed to allocate buffer");
    Value v = v_str(u8);
    free(u8);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "env", "get",  fn_env_get,  1, 1, false,
      "get(name) -> str|nil",   "str|nil", "raise:SIU-E0515", false, 115 },
    { "env", "has",  fn_env_has,  1, 1, false,
      "has(name) -> bool",      "bool",    "raise:SIU-E0515", false, 116 },
    { "env", "args", fn_env_args, 0, 0, false,
      "args() -> list<str>",    "list",    "none",            false, 117 },
    { "env", "cwd",  fn_env_cwd,  0, 0, false,
      "cwd() -> str",           "str",     "raise:SIU-E0604", false, 118 },
};

size_t mod_env_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
