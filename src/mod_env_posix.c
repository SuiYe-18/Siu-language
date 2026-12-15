/* POSIX implementation of env.*. The Windows file uses UTF-16 APIs; here
 * names and values are already UTF-8 byte strings, so getenv is enough. */
#include "stdlib.h"
#include "errors.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

static Status fn_env_get(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *name = NULL;
    if (nat_get_str(c, 0, &name) != SIU_OK) return SIU_ERR;

    const char *value = getenv(name->data);
    if (value == NULL) {
        nat_return_nil(c);
        return SIU_OK;
    }
    Value v = v_str(value);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_env_has(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *name = NULL;
    if (nat_get_str(c, 0, &name) != SIU_OK) return SIU_ERR;
    nat_return(c, v_bool(getenv(name->data) != NULL));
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
    char *cwd = getcwd(NULL, 0);
    if (!cwd) {
        return nat_raise(c, SIU_E0604, "cannot get current working directory: %s", strerror(errno));
    }
    Value v = v_str(cwd);
    free(cwd);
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
