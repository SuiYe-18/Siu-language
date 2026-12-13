/* mod_diag.c - docs/04 §19, 2 functions (doc_row 142..143)
 *   142 diag.warn(msg) -> nil   stderr: warning[SIU-W0901]: {msg}; with --no-warn, counted but not printed
 *   143 diag.info(msg) -> nil   stderr: siu: {msg}
 */
#include "stdlib.h"
#include "errors.h"

#include <stdio.h>

static Status fn_diag_warn(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *msg = NULL;
    if (nat_get_str(c, 0, &msg) != SIU_OK) return SIU_ERR;

    if (vm_no_warn(c->vm)) {
        vm_add_suppressed_warning(c->vm, 1);
        nat_return_nil(c);
        return SIU_OK;
    }
    fprintf(stderr, "warning[SIU-W0901]: %s\n", msg->data);
    if (c->span && c->span->file && c->span->file[0] != '\0') {
        fprintf(stderr, "  --> %s:%d:%d\n",
                c->span->file, c->span->line, c->span->col);
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_diag_info(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *msg = NULL;
    if (nat_get_str(c, 0, &msg) != SIU_OK) return SIU_ERR;
    fprintf(stderr, "siu: %s\n", msg->data);
    nat_return_nil(c);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "diag", "warn", fn_diag_warn, 1, 1, false,
      "warn(msg) -> nil", "nil", "raise:SIU-E0515", false, 142 },
    { "diag", "info", fn_diag_info, 1, 1, false,
      "info(msg) -> nil", "nil", "raise:SIU-E0515", false, 143 },
};

size_t mod_diag_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
