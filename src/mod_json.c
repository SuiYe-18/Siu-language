/* Siu json 模块（docs/04 §10，doc_row 102..104）
 *  102 json.parse(s) -> value        null→nil；整数→int（超 int64 → float）；对象→map；数组→list
 *  103 json.stringify(v) -> str     紧凑输出；fn/module/NaN/Inf → E0515（消息含值路径 $.a[0]）
 *  104 json.pretty(v, indent?) -> str  indent 默认 2、范围 0..8
 * 失败码：E0518（解析失败，消息含 detail 与“第 X 行第 Y 列”；嵌套过深含“嵌套过深”）；
 *        E0515（参数类型/取值非法、不可序列化值）。
 */
#include "stdlib.h"
#include "errors.h"
#include "strbuf.h"
#include "json_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SIU_MAX_JSON_DEPTH
#define SIU_MAX_JSON_DEPTH 200
#endif

/* JVal -> Siu Value（递归接管；OOM 走 E9000） */
static Status j2v(NativeCall *c, const JVal *j, Value *out) {
    switch (j->kind) {
        case J_NULL: *out = v_nil(); return SIU_OK;
        case J_BOOL: *out = v_bool(j->b); return SIU_OK;
        case J_INT:  *out = v_int(j->i); return SIU_OK;
        case J_FLOAT:*out = v_float(j->f); return SIU_OK;
        case J_STR: {
            *out = v_str(j->s);
            if (out->type == V_NIL) return nat_raise(c, SIU_E9000, "内存不足");
            return SIU_OK;
        }
        case J_ARR: {
            List *l = list_new();
            if (!l) return nat_raise(c, SIU_E9000, "内存不足");
            for (int i = 0; i < j->nitems; i++) {
                Value item;
                Status st = j2v(c, j->items[i], &item);
                if (st != SIU_OK) { list_release(l); return st; }
                if (!list_push(l, item)) {
                    value_release(item);
                    list_release(l);
                    return nat_raise(c, SIU_E9000, "内存不足");
                }
            }
            *out = v_list(l);
            return SIU_OK;
        }
        case J_OBJ: {
            Map *m = map_new();
            if (!m) return nat_raise(c, SIU_E9000, "内存不足");
            for (int i = 0; i < j->nitems; i++) {
                Value val;
                Status st = j2v(c, j->items[i], &val);
                if (st != SIU_OK) { map_release(m); return st; }
                if (!map_set(m, j->keys[i], val)) {
                    value_release(val);
                    map_release(m);
                    return nat_raise(c, SIU_E9000, "内存不足");
                }
            }
            *out = v_map(m);
            return SIU_OK;
        }
    }
    return nat_raise(c, SIU_E9000, "非法 JSON 值");
}

static Status fn_json_parse(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;

    char err[256];
    err[0] = '\0';
    int line = 0, col = 0;
    JVal *jv = json_internal_parse(s->data, s->len_bytes, SIU_MAX_JSON_DEPTH,
                                   err, sizeof err, &line, &col);
    if (!jv) {
        if (err[0] == '\0') snprintf(err, sizeof err, "无法解析");
        return nat_raise(c, SIU_E0518, "JSON 解析失败：%s（第 %d 行第 %d 列）",
                         err, line, col);
    }
    Value v;
    Status st = j2v(c, jv, &v);
    jv_free(jv);
    if (st != SIU_OK) return st;
    nat_return(c, v);
    return SIU_OK;
}

/* ---------- stringify / pretty：手写序列化，维护值路径 ---------- */

static Status emit_value(NativeCall *c, StrBuf *sb, const Value *v,
                         StrBuf *path, int indent, int depth);

static void path_push_restore(StrBuf *path, size_t old) {
    path->len = old;
    if (path->data) path->data[old] = '\0';
}

static Status emit_value(NativeCall *c, StrBuf *sb, const Value *v,
                         StrBuf *path, int indent, int depth) {
    if (depth > SIU_MAX_JSON_DEPTH) {
        return nat_raise(c, SIU_E0515, "JSON 嵌套过深，无法序列化（%s）", sb_cstr(path));
    }
    switch (v->type) {
        case V_NIL:
            sb_append(sb, "null");
            break;
        case V_BOOL:
            sb_append(sb, v->as.b ? "true" : "false");
            break;
        case V_INT:
            sb_appendf(sb, "%lld", (long long)v->as.i);
            break;
        case V_FLOAT: {
            char buf[64];
            if (!json_internal_number(v->as.f, buf, sizeof buf)) {
                return nat_raise(c, SIU_E0515,
                                 "无法序列化非有限数值（%g），路径 %s",
                                 v->as.f, sb_cstr(path));
            }
            sb_append(sb, buf);
            break;
        }
        case V_STR:
            if (!json_internal_escape_into(sb, v->as.s->data, v->as.s->len_bytes)) {
                return nat_raise(c, SIU_E9000, "内存不足");
            }
            break;
        case V_LIST: {
            List *l = v->as.l;
            sb_appendc(sb, '[');
            for (size_t i = 0; i < l->len; i++) {
                if (i) sb_appendc(sb, ',');
                if (indent > 0) {
                    sb_appendc(sb, '\n');
                    for (int k = 0; k < (depth + 1) * indent; k++) sb_appendc(sb, ' ');
                }
                size_t old = path->len;
                sb_appendf(path, "[%zu]", i);
                Status st = emit_value(c, sb, &l->items[i], path, indent, depth + 1);
                path_push_restore(path, old);
                if (st != SIU_OK) return st;
            }
            if (indent > 0 && l->len > 0) {
                sb_appendc(sb, '\n');
                for (int k = 0; k < depth * indent; k++) sb_appendc(sb, ' ');
            }
            sb_appendc(sb, ']');
            break;
        }
        case V_MAP: {
            Map *m = v->as.m;
            size_t n = map_len(m);
            sb_appendc(sb, '{');
            for (size_t i = 0; i < n; i++) {
                if (i) sb_appendc(sb, ',');
                if (indent > 0) {
                    sb_appendc(sb, '\n');
                    for (int k = 0; k < (depth + 1) * indent; k++) sb_appendc(sb, ' ');
                }
                const char *key = map_key_at(m, i);
                if (!key) return nat_raise(c, SIU_E9000, "内存不足");
                if (!json_internal_escape_into(sb, key, strlen(key))) {
                    return nat_raise(c, SIU_E9000, "内存不足");
                }
                sb_appendc(sb, ':');
                if (indent > 0) sb_appendc(sb, ' ');
                size_t old = path->len;
                sb_appendc(path, '.');
                sb_append(path, key);
                Value *mv = map_val_at(m, i);
                Status st = emit_value(c, sb, mv, path, indent, depth + 1);
                path_push_restore(path, old);
                if (st != SIU_OK) return st;
            }
            if (indent > 0 && n > 0) {
                sb_appendc(sb, '\n');
                for (int k = 0; k < depth * indent; k++) sb_appendc(sb, ' ');
            }
            sb_appendc(sb, '}');
            break;
        }
        case V_FN:
            return nat_raise(c, SIU_E0515, "无法序列化函数值，路径 %s", sb_cstr(path));
        case V_MODULE:
            return nat_raise(c, SIU_E0515, "无法序列化模块值，路径 %s", sb_cstr(path));
    }
    if (sb->oom) return nat_raise(c, SIU_E9000, "内存不足");
    return SIU_OK;
}

static Status json_stringify_impl(NativeCall *c, const Value *v, int indent) {
    StrBuf sb;
    sb_init(&sb);
    StrBuf path;
    sb_init(&path);
    sb_append(&path, "$");
    Status st = emit_value(c, &sb, v, &path, indent, 0);
    sb_free(&path);
    if (st != SIU_OK) { sb_free(&sb); return st; }
    if (sb.oom) { sb_free(&sb); return nat_raise(c, SIU_E9000, "内存不足"); }

    Value r = v_str(sb_cstr(&sb));
    sb_free(&sb);
    if (r.type == V_NIL) return nat_raise(c, SIU_E9000, "内存不足");
    nat_return(c, r);
    return SIU_OK;
}

static Status fn_json_stringify(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    return json_stringify_impl(c, &c->argv[0], 0);
}

static Status fn_json_pretty(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    int64_t indent = 2;
    if (c->argc == 2) {
        if (nat_get_int(c, 1, &indent) != SIU_OK) return SIU_ERR;
        if (indent < 0 || indent > 8) {
            return nat_raise(c, SIU_E0515,
                             "pretty 的第 2 个参数 indent 必须在 0..8 之间，实际是 %lld",
                             (long long)indent);
        }
    }
    return json_stringify_impl(c, &c->argv[0], (int)indent);
}

static const NativeEntry entries[] = {
    { "json", "parse",     fn_json_parse,     1, 1, false, "parse(s) -> value",                 "value", "raise:SIU-E0518", false, 102 },
    { "json", "stringify", fn_json_stringify, 1, 1, false, "stringify(v) -> str",               "str",   "raise:SIU-E0515", false, 103 },
    { "json", "pretty",    fn_json_pretty,    1, 2, false, "pretty(v, indent?) -> str",         "str",   "raise:SIU-E0515", false, 104 },
};

size_t mod_json_entries(const NativeEntry **out) {
    if (out) *out = entries;
    return sizeof entries / sizeof entries[0];
}
