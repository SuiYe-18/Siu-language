/* Siu 值模型（docs/07 §3）
 *
 * 所有权约定（务必遵守，否则必泄漏或二次释放）：
 *   - 所有 `v_*_owned` / `v_list` / `v_map` / `v_closure` / `v_module` 构造器
 *     **接管**传入对象的所有权（对象 rc 必须为 1），不再额外 retain。
 *   - `value_retain` / `value_release` 成对使用；容器持有元素的一份引用。
 *   - 取出元素（如 list_remove_at / map_get）时，返回的 Value 已 retain 一次，
 *     调用方负责 release。
 */
#ifndef SIU_VALUE_H
#define SIU_VALUE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "status.h"

typedef enum VType {
    V_NIL = 0,
    V_BOOL,
    V_INT,
    V_FLOAT,
    V_STR,
    V_LIST,
    V_MAP,
    V_FN,
    V_MODULE
} VType;

typedef struct Str {
    int    rc;
    size_t len_bytes;
    size_t len_cp;
    char  *data;      /* 始终 NUL 结尾，不可变 */
} Str;

typedef struct Value Value;
typedef struct Cell Cell;
typedef struct Closure Closure;
typedef struct Module Module;
typedef struct Map Map;          /* 不透明；实现见 hashmap.c */
typedef struct Proto Proto;      /* 定义见 bytecode.h */
struct NativeEntry;              /* 定义见 stdlib.h */

typedef struct List {
    int     rc;
    Value  *items;
    size_t  len;
    size_t  cap;
} List;

struct Value {
    VType type;
    union {
        bool      b;
        int64_t   i;
        double    f;
        Str      *s;
        List     *l;
        Map      *m;
        Closure  *fn;
        Module   *mod;
    } as;
};

struct Cell {
    int   rc;
    Value v;
};

struct Closure {
    int       rc;
    Proto    *proto;          /* 原生函数为 NULL */
    Cell    **upvals;
    int       nupvals;
    const struct NativeEntry *native;   /* 非 NULL 表示 146 个库函数之一 */
};

struct Module {
    int    rc;
    char  *name;
    Map   *exports;   /* 只读：写入只发生在模块初始化完成时 */
};

/* ---- 构造 ---- */
Value v_nil(void);
Value v_bool(bool b);
Value v_int(int64_t i);
Value v_float(double f);
Value v_str(const char *cstr);                 /* 复制；OOM 时 type=V_NIL 且 as.s=NULL */
Value v_str_owned(Str *s);
Value v_list(List *l);
Value v_map(Map *m);
Value v_closure(Closure *fn);
Value v_module(Module *mod);

Str  *str_new(const char *bytes, size_t len_bytes);   /* rc=1，计算码点数；失败 NULL */
Str  *str_from_cstr(const char *s);
Str  *str_concat(const Str *a, const Str *b);         /* 新串 */
bool  str_equals_cstr(const Str *s, const char *cstr);
bool  str_equals(const Str *a, const Str *b);

List *list_new(void);
List *list_new_cap(size_t cap);
void  list_retain(List *l);
void  list_release(List *l);
bool  list_push(List *l, Value v);                    /* 接管 v 的所有权 */
bool  list_insert(List *l, size_t idx, Value v);      /* idx <= len */
Value list_remove_at(List *l, size_t idx);            /* 已 retain，调用方 release */
void  list_clear(List *l);

Map   *map_new(void);
void   map_retain(Map *m);
void   map_release(Map *m);
size_t map_len(const Map *m);
bool   map_get(Map *m, const char *key, Value *out);  /* out 已 retain */
bool   map_set(Map *m, const char *key, Value v);     /* 接管 v；覆盖时 release 旧值 */
bool   map_remove(Map *m, const char *key);
const char *map_key_at(const Map *m, size_t index);   /* 插入顺序；越界 NULL */
Value *map_val_at(Map *m, size_t index);              /* 越界 NULL；不 retain */
const char *map_nearest_key(const Map *m, const char *key); /* 编辑距离最近且 <=2，否则 NULL */

Closure *closure_new(Proto *proto, int nupvals);
Closure *closure_new_native(const struct NativeEntry *entry);
void     closure_release(Closure *fn);
Module  *module_new(const char *name, Map *exports);  /* 接管 exports */

/* ---- 生命周期 ---- */
void value_retain(Value v);
void value_release(Value v);

/* ---- 类型与展示 ---- */
const char *vtype_name(VType t);                      /* "nil"/"bool"/... */
char *value_to_str(const Value *v);                   /* str() 规则，字符串不加引号；malloc */
char *value_inspect(const Value *v);                  /* 容器内部展示，字符串带双引号；malloc */
bool  value_is_number(const Value *v);
double value_as_double(const Value *v);               /* 调用方保证是数值 */

/* ---- 比较 ---- */
bool value_equal(const Value *a, const Value *b);     /* 深比较，永不失败 */

#endif /* SIU_VALUE_H */
