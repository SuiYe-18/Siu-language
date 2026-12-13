/* Siu internal JSON infrastructure (shared by bytecode.c's container read/write and mod_json.c)
 * Not exposed to the Siu language; provides C-layer parsing/serialization/construction only.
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
    char    *s;        /* J_STR text (NUL-terminated) */
    size_t   s_len;
    struct JVal **items;   /* values of J_ARR / J_OBJ */
    char   **keys;         /* J_OBJ only, aligned with items */
    int      nitems;
    int      cap;
    int      line;         /* 1-based, for E0518 */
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

/* On parse failure returns NULL and writes the reason and location into err/err_line/err_col */
JVal *json_internal_parse(const char *text, size_t len, int depth_limit,
                          char *err, size_t errcap, int *err_line, int *err_col);

/* Serialize: compact or indented (indent 2 means 2 spaces, 0 means compact) */
char *json_internal_stringify(const JVal *v, int indent);

/* JSON string escaping (written to sb, including leading and trailing double quotes) */
bool  json_internal_escape_into(StrBuf *sb, const char *s, size_t len);

/* Format a double per JSON rules (reject NaN/Inf, return false) */
bool  json_internal_number(double v, char *buf, size_t cap);

#endif /* SIU_JSON_INTERNAL_H */
