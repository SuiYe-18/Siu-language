/* mod_fmt.c — docs/04 §17，5 个函数（doc_row 134..138）
 *   134 fmt.format(template, ...args) -> str  {} 顺序占位；{{/}} 转义；参数个数严格匹配
 *   135 fmt.hex(n)   -> str   非负 int，不带前缀小写十六进制
 *   136 fmt.bin(n)   -> str   非负 int，二进制
 *   137 fmt.oct(n)   -> str   非负 int，八进制
 *   138 fmt.fixed(x, digits) -> str  定点小数 digits 0..12
 * 失败码：E0506（参数个数），E0515（类型/取值非法）。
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
    /* 第一遍：数 {} 占位个数（忽略 {{ }}） */
    const char *p = tpl->data;
    for (const char *q = p; *q; q++) {
        if (*q == '{') {
            if (q[1] == '{') { q++; continue; }
            if (q[1] == '}') { expected++; q++; continue; }
            /* 单个 { 后面不是 } — 视为非法模板 */
            return nat_raise(c, SIU_E0515,
                "fmt.format 模板里第 %lld 个字符是孤立的 '{'（应写成 {{ 或 {}）",
                (long long)(q - p + 1));
        }
        if (*q == '}') {
            if (q[1] == '}') { q++; continue; }
            return nat_raise(c, SIU_E0515,
                "fmt.format 模板里第 %lld 个字符是孤立的 '}'（应写成 }}）",
                (long long)(q - p + 1));
        }
    }
    int got = c->argc - 1;
    if (expected != got) {
        return nat_raise(c, SIU_E0506,
            "函数 \"fmt.format\" 需要 %d 个占位参数，模板里有 %d 个 {}，实际传了 %d 个",
            expected, expected, got);
    }

    /* 第二遍：展开 */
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
        return nat_raise(c, SIU_E9000, "fmt.format 分配内存失败");
    }
    char *out = sb_take(&sb);
    sb_free(&sb);
    if (!out) return nat_raise(c, SIU_E9000, "fmt.format 分配内存失败");
    Value v = v_str(out);
    free(out);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "构造字符串失败");
    nat_return(c, v);
    return SIU_OK;
}

/* 把非负 int 转成 base 表示（2/8/16），小写，无前缀 */
static Status int_to_base(NativeCall *c, int base, const char *digits) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t n = 0;
    if (nat_get_int(c, 0, &n) != SIU_OK) return SIU_ERR;
    if (n < 0) {
        return nat_raise(c, SIU_E0515,
            "fmt.%s 只接受非负整数，实际是 %lld（建议用 hash.hex 或 fmt.format）",
            base == 16 ? "hex" : (base == 8 ? "oct" : "bin"),
            (long long)n);
    }
    char buf[130];
    if (n == 0) {
        nat_return(c, v_str("0"));
        return SIU_OK;
    }
    /* 从低位往高位写，再倒序 */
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
            "fmt.fixed 的 digits 必须在 0..12 之间，实际是 %lld",
            (long long)digits);
    }
    if (!isfinite(x)) {
        return nat_raise(c, SIU_E0515,
            "fmt.fixed 不能格式化非有限值 %g", x);
    }
    char buf[64];
    int r = snprintf(buf, sizeof buf, "%.*f", (int)digits, x);
    if (r <= 0 || (size_t)r >= sizeof buf) {
        return nat_raise(c, SIU_E9000, "fmt.fixed 格式化失败");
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
