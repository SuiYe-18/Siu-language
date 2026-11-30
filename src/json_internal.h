/* Siu 内部 JSON 基础设施（bytecode.c 的容器读写 与 mod_json.c 共用）
 * 对外不暴露给 Siu 语言；只提供 C 层解析/序列化/构造。
 */
#ifndef SIU_JSON_INTERNAL_H
#define SIU_JSON_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "strbuf.h"

typedef enum JKind { J_NULL = 0, J_BOOL, J_INT, J_FLOAT, J_STR, J_ARR, J_OBJ } JKind;

typedef struct JVal {
    JKind    kind;
    bool     b;
    int64_t  i;
    double   f;
    char    *s;        /* J_STR 文本（NUL 结尾） */
    size_t   s_len;
    struct JVal **items;   /* J_ARR / J_OBJ 的值 */
    char   **keys;         /* 仅 J_OBJ，与 items 对齐 */
    int      nitems;
    int      cap;
    int      line;         /* 1 基，供 E0518 */
    int      col;
} JVal;

JVal *jv_null(void);
JVal *jv_bool(bool b);
JVal *jv_int(int64_t i);
JVal *jv_float(double f);
JVal *jv_str(const char *s);
JVal *jv_arr(void);
JVal *jv_obj(void);
bool  jv_arr_push(JVal *arr, JVal *item);
bool  jv_obj_set(JVal *obj, const char *key, JVal *item);
const JVal *jv_obj_get(const JVal *obj, const char *key);
void  jv_free(JVal *v);

/* 解析失败返回 NULL，并在 err/err_line/err_col 写入原因与位置 */
JVal *json_internal_parse(const char *text, size_t len, int depth_limit,
                          char *err, size_t errcap, int *err_line, int *err_col);

/* 序列化：紧凑或缩进（indent 2 表示 2 空格，0 表示紧凑） */
char *json_internal_stringify(const JVal *v, int indent);

/* JSON 字符串转义（写入 sb，含首尾双引号） */
bool  json_internal_escape_into(StrBuf *sb, const char *s, size_t len);

/* 把浮点按 JSON 规则格式化（拒绝 NaN/Inf，返回 false） */
bool  json_internal_number(double v, char *buf, size_t cap);

#endif /* SIU_JSON_INTERNAL_H */
