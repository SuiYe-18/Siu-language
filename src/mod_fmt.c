/* mod_fmt.c - docs/04 §17, 5 functions (doc_row 134..138)
 *   134 fmt.format(template, ...args) -> str  positional {} placeholders; {{/}} escaped; argument count must match exactly
 *   135 fmt.hex(n)   -> str   non-negative int, lowercase hexadecimal without prefix
 *   136 fmt.bin(n)   -> str   non-negative int, binary
 *   137 fmt.oct(n)   -> str   non-negative int, octal
 *   138 fmt.fixed(x, digits) -> str  fixed-point decimal, digits 0..12
 * Failure codes: E0506 (argument count), E0515 (invalid type/value).
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

static Status fn_fmt_format(NativeCall *c) {
    if (nat_check_arity(c, 1, -1) != SIU_OK) return SIU_ERR;
    Str *tpl = NULL;
    if (nat_get_str(c, 0, &tpl) != SIU_OK) return SIU_ERR;

    int expected = 0;
    /* First pass: count {} placeholders (ignore {{ }}) */
    const char *p = tpl->data;
    for (const char *q = p; *q; q++) {
        if (*q == '{') {
            if (q[1] == '{') { q++; continue; }
            if (q[1] == '}') { expected++; q++; continue; }
            /* A lone { not followed by } - treated as an invalid template */
            return nat_raise(c, SIU_E0515,
                "fmt.format: character %lld in the template is a lone '{' (write {{ or {} instead)",
                (long long)(q - p + 1));
        }
        if (*q == '}') {
            if (q[1] == '}') { q++; continue; }
            return nat_raise(c, SIU_E0515,
                "fmt.format: character %lld in the template is a lone '}' (write }} instead)",
                (long long)(q - p + 1));
        }
    }
    int got = c->argc - 1;
    if (expected != got) {
        return nat_raise(c, SIU_E0506,
            "function \"fmt.format\" expects %d placeholder arguments, the template has %d {}, but %d were passed",
            expected, expected, got);
    }

    /* Second pass: expand */
    StrBuf sb;
    sb_init(&sb);
    int ai = 0;
    for (const char *q = p; *q; q++) {
        if (*q == '{' && q[1] == '{') { sb_appendc(&sb, '{'); q++; continue; }
        if (*q == '}' && q[1] == '}') { sb_appendc(&sb, '}'); q++; continue; }
        if (*q == '{' && q[1] == '}') {
            char *s = value_to_str(&c->argv[1 + ai]);
            ai++;
            if (s) { sb_append(&sb, s); siu_free(s); }
            q++;
            continue;
        }
        sb_appendc(&sb, *q);
    }
    if (sb.oom) {
        sb_free(&sb);
        return nat_raise(c, SIU_E9000, "fmt.format memory allocation failed");
    }
    char *out = sb_take(&sb);
    sb_free(&sb);
    if (!out) return nat_raise(c, SIU_E9000, "fmt.format memory allocation failed");
    Value v = v_str(out);
    free(out);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

/* Convert a non-negative int to base representation (2/8/16), lowercase, no prefix */
static Status int_to_base(NativeCall *c, int base, const char *digits) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t n = 0;
    if (nat_get_int(c, 0, &n) != SIU_OK) return SIU_ERR;
    if (n < 0) {
        return nat_raise(c, SIU_E0515,
            "fmt.%s accepts only non-negative integers, got %lld (consider hash.hex or fmt.format)",
            base == 16 ? "hex" : (base == 8 ? "oct" : "bin"),
            (long long)n);
    }
    char buf[130];
    if (n == 0) {
        nat_return(c, v_str("0"));
        return SIU_OK;
    }
    /* Write from least to most significant digit, then reverse */
    char tmp[130];
    int i = 0;
    uint64_t x = (uint64_t)n;
    while (x > 0 && i < 129) {
        tmp[i++] = digits[x % (uint64_t)base];
        x /= (uint64_t)base;
    }
    for (int k = 0; k < i; k++) buf[k] = tmp[i - 1 - k];
    buf[i] = '\0';
    nat_return(c, v_str(buf));
    return SIU_OK;
}

static Status fn_fmt_hex(NativeCall *c) {
    return int_to_base(c, 16, "0123456789abcdef");
}
static Status fn_fmt_oct(NativeCall *c) {
    return int_to_base(c, 8, "01234567");
}
static Status fn_fmt_bin(NativeCall *c) {
    return int_to_base(c, 2, "01");
}

static Status fn_fmt_fixed(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    double x = 0;
    if (nat_get_num(c, 0, &x) != SIU_OK) return SIU_ERR;
    int64_t digits = 0;
    if (nat_get_int(c, 1, &digits) != SIU_OK) return SIU_ERR;
    if (digits < 0 || digits > 12) {
        return nat_raise(c, SIU_E0515,
            "fmt.fixed: digits must be between 0 and 12, got %lld",
            (long long)digits);
    }
    if (!isfinite(x)) {
        return nat_raise(c, SIU_E0515,
            "fmt.fixed cannot format non-finite value %g", x);
    }
    char buf[64];
    int r = snprintf(buf, sizeof buf, "%.*f", (int)digits, x);
    if (r <= 0 || (size_t)r >= sizeof buf) {
        return nat_raise(c, SIU_E9000, "fmt.fixed formatting failed");
    }
    nat_return(c, v_str(buf));
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "fmt", "format", fn_fmt_format, 1, -1, true,
      "format(template, ...args) -> str", "str", "raise:SIU-E0506/E0515", false, 134 },
    { "fmt", "hex",    fn_fmt_hex,    1, 1, false,
      "hex(n) -> str",                    "str", "raise:SIU-E0515",       false, 135 },
    { "fmt", "bin",    fn_fmt_bin,    1, 1, false,
      "bin(n) -> str",                    "str", "raise:SIU-E0515",       false, 136 },
    { "fmt", "oct",    fn_fmt_oct,    1, 1, false,
      "oct(n) -> str",                    "str", "raise:SIU-E0515",       false, 137 },
    { "fmt", "fixed",  fn_fmt_fixed,  2, 2, false,
      "fixed(x, digits) -> str",          "str", "raise:SIU-E0515",       false, 138 },
};

size_t mod_fmt_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
