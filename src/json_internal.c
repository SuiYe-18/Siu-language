/* Siu 内部 JSON 基础设施：严格解析 + 序列化（docs/07 §9，深度上限 200）。
 * 对外不暴露给 Siu 语言；只提供 C 层解析/序列化/构造。
 */
#include "json_internal.h"
#include "common.h"
#include "utf8.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <ctype.h>

/* ================= JVal 构造 / 释放 ================= */

static JVal *jv_new(JKind k) {
    JVal *v = (JVal *)siu_calloc(1, sizeof(JVal));
    if (v == NULL) {
        return NULL;
    }
    v->kind = k;
    return v;
}

JVal *jv_null(void) { return jv_new(J_NULL); }
JVal *jv_bool(bool b) {
    JVal *v = jv_new(J_BOOL);
    if (v) v->b = b;
    return v;
}
JVal *jv_int(int64_t i) {
    JVal *v = jv_new(J_INT);
    if (v) v->i = i;
    return v;
}
JVal *jv_float(double f) {
    JVal *v = jv_new(J_FLOAT);
    if (v) v->f = f;
    return v;
}

JVal *jv_str(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    JVal *v = jv_new(J_STR);
    if (v == NULL) {
        return NULL;
    }
    size_t n = strlen(s);
    v->s = (char *)siu_malloc(n + 1);
    if (v->s == NULL) {
        siu_free(v);
        return NULL;
    }
    memcpy(v->s, s, n + 1);
    v->s_len = n;
    return v;
}

JVal *jv_arr(void) { return jv_new(J_ARR); }
JVal *jv_obj(void) { return jv_new(J_OBJ); }

static bool jv_grow(JVal *v) {
    int ncap = v->cap == 0 ? 4 : v->cap * 2;
    if (ncap < v->cap) {
        return false;
    }
    JVal **ni = (JVal **)siu_realloc(v->items, (size_t)ncap * sizeof(JVal *));
    if (ni == NULL) {
        return false;
    }
    v->items = ni;
    if (v->kind == J_OBJ) {
        char **nk = (char **)siu_realloc(v->keys, (size_t)ncap * sizeof(char *));
        if (nk == NULL) {
            return false;
        }
        v->keys = nk;
    }
    v->cap = ncap;
    return true;
}

/* 所有权契约（唯一一份，勿再改）：
 *   jv_arr_push / jv_obj_set 成功时**接管** item 的所有权；
 *   **失败时不接管**，item 仍归调用方，由调用方 jv_free（或继续持有）。
 *   这样绝不会出现"帮助函数和调用方各 free 一次"的双重释放。 */
bool jv_arr_push(JVal *arr, JVal *item) {
    if (arr == NULL || arr->kind != J_ARR || item == NULL) {
        return false;
    }
    if (arr->nitems == arr->cap) {
        if (!jv_grow(arr)) {
            return false;
        }
    }
    arr->items[arr->nitems++] = item;
    return true;
}

bool jv_obj_set(JVal *obj, const char *key, JVal *item) {
    if (obj == NULL || obj->kind != J_OBJ || key == NULL || item == NULL) {
        return false;
    }
    for (int i = 0; i < obj->nitems; i++) {
        if (strcmp(obj->keys[i], key) == 0) {
            jv_free(obj->items[i]);
            obj->items[i] = item;
            return true;
        }
    }
    if (obj->nitems == obj->cap) {
        if (!jv_grow(obj)) {
            return false;
        }
    }
    char *k = siu_strdup(key);
    if (k == NULL) {
        return false;
    }
    obj->keys[obj->nitems] = k;
    obj->items[obj->nitems] = item;
    obj->nitems++;
    return true;
}

const JVal *jv_obj_get(const JVal *obj, const char *key) {
    if (obj == NULL || obj->kind != J_OBJ || key == NULL) {
        return NULL;
    }
    for (int i = 0; i < obj->nitems; i++) {
        if (strcmp(obj->keys[i], key) == 0) {
            return obj->items[i];
        }
    }
    return NULL;
}

static void jv_free_depth(JVal *v, int depth);

void jv_free(JVal *v) {
    /* 防御式释放：kind 不合法 或 嵌套超过 128 层时直接放弃遍历，
     * 保证即使堆被破坏也不会因为自递归把 C 栈打爆。 */
    jv_free_depth(v, 0);
}

static void jv_free_depth(JVal *v, int depth) {
    if (v == NULL) {
        return;
    }
    if (depth > 128) {
        return;
    }
    if (v->kind == J_STR) {
        siu_free(v->s);
    } else if (v->kind == J_ARR || v->kind == J_OBJ) {
        if (v->nitems < 0 || v->items == NULL) {
            /* 结构已损坏：只释放自身，不再向下遍历 */
        } else {
            for (int i = 0; i < v->nitems; i++) {
                jv_free_depth(v->items[i], depth + 1);
            }
        }
        siu_free(v->items);
        if (v->kind == J_OBJ) {
            if (v->keys != NULL && v->nitems >= 0) {
                for (int i = 0; i < v->nitems; i++) {
                    siu_free(v->keys[i]);
                }
            }
            siu_free(v->keys);
        }
    } else if (v->kind != J_NULL && v->kind != J_BOOL &&
               v->kind != J_INT && v->kind != J_FLOAT) {
        /* 非法 kind：不触碰内部指针 */
    }
    siu_free(v);
}

/* ================= 解析器 ================= */

typedef struct {
    const char *text;
    size_t      len;
    size_t      pos;
    int         line;
    int         col;
    int         depth;
    int         depth_limit;
    char       *err;
    size_t      errcap;
    int        *eline;
    int        *ecol;
} P;

static JVal *perr(P *p, const char *msg) {
    if (p->err && p->errcap) {
        snprintf(p->err, p->errcap, "%s", msg);
    }
    if (p->eline) *p->eline = p->line;
    if (p->ecol)  *p->ecol = p->col;
    return NULL;
}

static char peek(P *p) {
    return p->pos < p->len ? p->text[p->pos] : '\0';
}

static void adv(P *p) {
    if (p->pos >= p->len) return;
    char c = p->text[p->pos];
    p->pos++;
    if (c == '\n') { p->line++; p->col = 1; }
    else          { p->col++; }
}

static void skip_ws(P *p) {
    while (p->pos < p->len) {
        char c = p->text[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            adv(p);
        } else {
            break;
        }
    }
}

static JVal *parse_value(P *p);

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 解析一个 \uXXXX，成功写 *cp 并返回 true */
static bool parse_hex4(P *p, uint32_t *cp) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = peek(p);
        int d = hexval(c);
        if (d < 0) return false;
        v = (v << 4) | (uint32_t)d;
        adv(p);
    }
    *cp = v;
    return true;
}

/* 入口已消费开引号；返回 NUL 结尾字符串（malloc） */
static char *parse_string(P *p) {
    StrBuf sb;
    sb_init(&sb);
    for (;;) {
        char c = peek(p);
        if (c == '\0') {
            sb_free(&sb);
            return NULL;
        }
        if (c == '"') {
            adv(p);
            return sb_take(&sb);
        }
        if (c == '\\') {
            adv(p);
            char e = peek(p);
            adv(p);
            switch (e) {
                case '"':  sb_appendc(&sb, '"');  break;
                case '\\': sb_appendc(&sb, '\\'); break;
                case '/':  sb_appendc(&sb, '/');  break;
                case 'b':  sb_appendc(&sb, '\b'); break;
                case 'f':  sb_appendc(&sb, '\f'); break;
                case 'n':  sb_appendc(&sb, '\n'); break;
                case 'r':  sb_appendc(&sb, '\r'); break;
                case 't':  sb_appendc(&sb, '\t'); break;
                case 'u': {
                    uint32_t cp;
                    if (!parse_hex4(p, &cp)) {
                        sb_free(&sb);
                        return NULL;
                    }
                    /* 代理对 */
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (peek(p) == '\\' && p->pos + 1 < p->len && p->text[p->pos + 1] == 'u') {
                            adv(p); adv(p);
                            uint32_t lo;
                            if (!parse_hex4(p, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
                                sb_free(&sb);
                                return NULL;
                            }
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    char tmp[4];
                    size_t n = utf8_write_cp(tmp, cp);
                    if (n == 0 || !sb_append_len(&sb, tmp, n)) {
                        sb_free(&sb);
                        return NULL;
                    }
                    break;
                }
                default:
                    sb_free(&sb);
                    return NULL;
            }
        } else {
            sb_appendc(&sb, c);
            adv(p);
        }
    }
}

static JVal *parse_number(P *p) {
    size_t start = p->pos;
    if (peek(p) == '-') adv(p);
    if (peek(p) == '0') {
        adv(p);
    } else if (isdigit((unsigned char)peek(p))) {
        while (isdigit((unsigned char)peek(p))) adv(p);
    } else {
        return NULL;
    }
    bool isfloat = false;
    if (peek(p) == '.') {
        isfloat = true;
        adv(p);
        if (!isdigit((unsigned char)peek(p))) return NULL;
        while (isdigit((unsigned char)peek(p))) adv(p);
    }
    if (peek(p) == 'e' || peek(p) == 'E') {
        isfloat = true;
        adv(p);
        if (peek(p) == '+' || peek(p) == '-') adv(p);
        if (!isdigit((unsigned char)peek(p))) return NULL;
        while (isdigit((unsigned char)peek(p))) adv(p);
    }
    size_t n = p->pos - start;
    char tmp[64];
    if (n >= sizeof tmp) return NULL;
    memcpy(tmp, p->text + start, n);
    tmp[n] = '\0';

    if (!isfloat) {
        char *end = NULL;
        long long v = strtoll(tmp, &end, 10);
        if (end && *end == '\0' && v >= INT64_MIN && v <= INT64_MAX) {
            return jv_int((int64_t)v);
        }
        /* 超出 int64 → float */
    }
    char *end = NULL;
    double d = strtod(tmp, &end);
    if (end == NULL || *end != '\0') {
        return NULL;
    }
    return jv_float(d);
}

static JVal *parse_literal(P *p, const char *lit, JVal *v) {
    size_t n = strlen(lit);
    if (p->pos + n <= p->len && memcmp(p->text + p->pos, lit, n) == 0) {
        for (size_t i = 0; i < n; i++) adv(p);
        return v;
    }
    jv_free(v);
    return NULL;
}

static JVal *parse_array(P *p) {
    adv(p); /* [ */
    p->depth++;
    if (p->depth > p->depth_limit) {
        p->depth--;
        return perr(p, "嵌套过深");
    }
    JVal *arr = jv_arr();
    if (arr == NULL) { p->depth--; return NULL; }
    skip_ws(p);
    if (peek(p) == ']') { adv(p); p->depth--; return arr; }
    for (;;) {
        skip_ws(p);
        JVal *item = parse_value(p);
        if (item == NULL) {
            jv_free(arr);
            p->depth--;
            return NULL;
        }
        if (!jv_arr_push(arr, item)) {
            jv_free(item);
            jv_free(arr);
            p->depth--;
            return NULL;
        }
        skip_ws(p);
        char c = peek(p);
        if (c == ',') { adv(p); }
        else if (c == ']') { adv(p); break; }
        else {
            jv_free(arr);
            p->depth--;
            return perr(p, "数组缺逗号或右括号");
        }
    }
    p->depth--;
    return arr;
}

static JVal *parse_object(P *p) {
    adv(p); /* { */
    p->depth++;
    if (p->depth > p->depth_limit) {
        p->depth--;
        return perr(p, "嵌套过深");
    }
    JVal *obj = jv_obj();
    if (obj == NULL) { p->depth--; return NULL; }
    skip_ws(p);
    if (peek(p) == '}') { adv(p); p->depth--; return obj; }
    for (;;) {
        skip_ws(p);
        if (peek(p) != '"') {
            jv_free(obj);
            p->depth--;
            return perr(p, "对象键必须是字符串");
        }
        adv(p); /* 开引号 */
        char *key = parse_string(p);
        if (key == NULL) {
            jv_free(obj);
            p->depth--;
            return perr(p, "非法对象键");
        }
        skip_ws(p);
        if (peek(p) != ':') {
            siu_free(key);
            jv_free(obj);
            p->depth--;
            return perr(p, "对象缺冒号");
        }
        adv(p);
        skip_ws(p);
        JVal *val = parse_value(p);
        if (val == NULL) {
            siu_free(key);
            jv_free(obj);
            p->depth--;
            return NULL;
        }
        if (!jv_obj_set(obj, key, val)) {
            siu_free(key);
            jv_free(val);
            jv_free(obj);
            p->depth--;
            return NULL;
        }
        siu_free(key);
        skip_ws(p);
        char c = peek(p);
        if (c == ',') { adv(p); }
        else if (c == '}') { adv(p); break; }
        else {
            jv_free(obj);
            p->depth--;
            return perr(p, "对象缺逗号或右花括号");
        }
    }
    p->depth--;
    return obj;
}

static JVal *parse_value(P *p) {
    skip_ws(p);
    char c = peek(p);
    switch (c) {
        case '{':  return parse_object(p);
        case '[':  return parse_array(p);
        case '"': {
            adv(p);
            char *s = parse_string(p);
            if (s == NULL) return perr(p, "非法字符串");
            JVal *v = jv_str("");
            if (v == NULL) { siu_free(s); return NULL; }
            siu_free(v->s);
            v->s = s;
            v->s_len = strlen(s);
            return v;
        }
        case 't':  return parse_literal(p, "true",  jv_bool(true));
        case 'f':  return parse_literal(p, "false", jv_bool(false));
        case 'n':  return parse_literal(p, "null",  jv_null());
        case '-':
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
            return parse_number(p);
        default:
            return perr(p, "非法 JSON 值");
    }
}

JVal *json_internal_parse(const char *text, size_t len, int depth_limit,
                          char *err, size_t errcap, int *err_line, int *err_col) {
    if (text == NULL) {
        if (err && errcap) snprintf(err, errcap, "空输入");
        return NULL;
    }
    P p;
    p.text = text;
    p.len = len;
    p.pos = 0;
    p.line = 1;
    p.col = 1;
    p.depth = 0;
    p.depth_limit = depth_limit > 0 ? depth_limit : 200;
    p.err = err;
    p.errcap = errcap;
    p.eline = err_line;
    p.ecol = err_col;

    JVal *v = parse_value(&p);
    if (v == NULL) {
        return NULL;
    }
    skip_ws(&p);
    if (p.pos != p.len) {
        jv_free(v);
        return perr(&p, "JSON 末尾有多余内容");
    }
    return v;
}

/* ================= 序列化 ================= */

bool json_internal_escape_into(StrBuf *sb, const char *s, size_t len) {
    if (!sb_appendc(sb, '"')) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  if (!sb_append(sb, "\\\"")) return false; break;
            case '\\': if (!sb_append(sb, "\\\\")) return false; break;
            case '\b': if (!sb_append(sb, "\\b"))  return false; break;
            case '\f': if (!sb_append(sb, "\\f"))  return false; break;
            case '\n': if (!sb_append(sb, "\\n"))  return false; break;
            case '\r': if (!sb_append(sb, "\\r"))  return false; break;
            case '\t': if (!sb_append(sb, "\\t"))  return false; break;
            default:
                if (c < 0x20) {
                    if (!sb_appendf(sb, "\\u%04x", (unsigned)c)) return false;
                } else {
                    if (!sb_appendc(sb, (char)c)) return false;
                }
        }
    }
    return sb_appendc(sb, '"');
}

bool json_internal_number(double v, char *buf, size_t cap) {
    if (isnan(v) || isinf(v)) {
        return false; /* 拒绝 NaN/Inf */
    }
    if (v == 0.0) {
        snprintf(buf, cap, "%s", signbit(v) ? "-0.0" : "0.0");
        return true;
    }
    for (int p = 1; p <= 17; p++) {
        char fmt[16];
        snprintf(fmt, sizeof fmt, "%%.%dg", p);
        char tmp[64];
        snprintf(tmp, sizeof tmp, fmt, v);
        char *end = NULL;
        double back = strtod(tmp, &end);
        if (memcmp(&back, &v, sizeof(double)) == 0) {
            bool hasdot = strchr(tmp, '.') || strchr(tmp, 'e') || strchr(tmp, 'E');
            snprintf(buf, cap, hasdot ? "%s" : "%s.0", tmp);
            return true;
        }
    }
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%.17g", v);
    bool hasdot = strchr(tmp, '.') || strchr(tmp, 'e') || strchr(tmp, 'E');
    snprintf(buf, cap, hasdot ? "%s" : "%s.0", tmp);
    return true;
}

static void indent_into(StrBuf *sb, int n) {
    for (int i = 0; i < n; i++) {
        sb_appendc(sb, ' ');
    }
}

static void stringify_into(StrBuf *sb, const JVal *v, int depth, int indent) {
    switch (v->kind) {
        case J_NULL: sb_append(sb, "null"); break;
        case J_BOOL: sb_append(sb, v->b ? "true" : "false"); break;
        case J_INT:  sb_appendf(sb, "%lld", (long long)v->i); break;
        case J_FLOAT: {
            char buf[64];
            json_internal_number(v->f, buf, sizeof buf);
            sb_append(sb, buf);
            break;
        }
        case J_STR:
            json_internal_escape_into(sb, v->s, v->s_len);
            break;
        case J_ARR: {
            sb_appendc(sb, '[');
            for (int i = 0; i < v->nitems; i++) {
                if (i) sb_append(sb, ",");
                if (indent > 0) {
                    sb_appendc(sb, '\n');
                    indent_into(sb, (depth + 1) * indent);
                }
                stringify_into(sb, v->items[i], depth + 1, indent);
            }
            if (indent > 0 && v->nitems > 0) {
                sb_appendc(sb, '\n');
                indent_into(sb, depth * indent);
            }
            sb_appendc(sb, ']');
            break;
        }
        case J_OBJ: {
            sb_appendc(sb, '{');
            for (int i = 0; i < v->nitems; i++) {
                if (i) sb_append(sb, ",");
                if (indent > 0) {
                    sb_appendc(sb, '\n');
                    indent_into(sb, (depth + 1) * indent);
                }
                json_internal_escape_into(sb, v->keys[i], strlen(v->keys[i]));
                sb_appendc(sb, ':');
                if (indent > 0) sb_appendc(sb, ' ');
                stringify_into(sb, v->items[i], depth + 1, indent);
            }
            if (indent > 0 && v->nitems > 0) {
                sb_appendc(sb, '\n');
                indent_into(sb, depth * indent);
            }
            sb_appendc(sb, '}');
            break;
        }
    }
}

char *json_internal_stringify(const JVal *v, int indent) {
    StrBuf sb;
    sb_init(&sb);
    stringify_into(&sb, v, 0, indent);
    return sb_take(&sb);
}
