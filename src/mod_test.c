/* mod_test.c - docs/04 §18, 3 functions (doc_row 139..141)
 *   139 test.assert_eq(actual, expected, msg?) -> nil   deep compare; failure E0508
 *   140 test.assert_true(cond, msg?) -> nil             non-bool -> E0510; false -> E0508
 *   141 test.fail(msg) -> never                         msg must be str -> E0509
 */
#include "stdlib.h"
#include "errors.h"

#include <stdlib.h>

static Status fn_assert_eq(NativeCall *c) {
    if (nat_check_arity(c, 2, 3) != SIU_OK) return SIU_ERR;
    const Value *act = &c->argv[0];
    const Value *exp = &c->argv[1];
    if (value_equal(act, exp)) {
        nat_return_nil(c);
        return SIU_OK;
    }
    char *a = value_inspect(act);
    char *e = value_inspect(exp);
    const char *as = a ? a : "?";
    const char *es = e ? e : "?";
    if (c->argc >= 3) {
        Str *msg = NULL;
        if (nat_get_str(c, 2, &msg) != SIU_OK) { free(a); free(e); return SIU_ERR; }
        Status r = nat_raise(c, SIU_E0508,
            "assertion failed: expected %s, got %s: %s", es, as, msg->data);
        free(a); free(e);
        return r;
    }
    Status r = nat_raise(c, SIU_E0508, "assertion failed: expected %s, got %s", es, as);
    free(a); free(e);
    return r;
}

static Status fn_assert_true(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    const Value *cond = &c->argv[0];
    if (cond->type != V_BOOL) {
        return nat_raise(c, SIU_E0510,
            "condition must be a bool, got %s", vtype_name(cond->type));
    }
    if (cond->as.b) {
        nat_return_nil(c);
        return SIU_OK;
    }
    if (c->argc >= 2) {
        Str *msg = NULL;
        if (nat_get_str(c, 1, &msg) != SIU_OK) return SIU_ERR;
        return nat_raise(c, SIU_E0508, "assertion failed: %s", msg->data);
    }
    return nat_raise(c, SIU_E0508, "assertion failed: condition is false");
}

static Status fn_fail(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *msg = NULL;
    if (nat_get_str(c, 0, &msg) != SIU_OK) return SIU_ERR;
    return nat_raise(c, SIU_E0509, "program raised an error: %s", msg->data);
}

static const NativeEntry entries[] = {
    { "test", "assert_eq",   fn_assert_eq,   2, 3, false,
      "assert_eq(actual, expected, msg?) -> nil", "nil", "raise:SIU-E0508", false, 139 },
    { "test", "assert_true", fn_assert_true, 1, 2, false,
      "assert_true(cond, msg?) -> nil",           "nil", "raise:SIU-E0508/E0510", false, 140 },
    { "test", "fail",        fn_fail,        1, 1, false,
      "fail(msg) -> never",                       "never", "raise:SIU-E0509/E0515", false, 141 },
};

size_t mod_test_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
