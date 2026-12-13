/* Siu value model (docs/07 section 3)
 *
 * Ownership rules (follow these strictly; otherwise leaks or double frees
 * are guaranteed):
 *   - All `v_*_owned` / `v_list` / `v_map` / `v_closure` / `v_module`
 *     constructors **take over** ownership of the passed object (its rc must
 *     be 1) and do not retain it again.
 *   - `value_retain` / `value_release` are used in pairs; a container holds
 *     one reference to each element.
 *   - When an element is taken out (e.g. list_remove_at / map_get), the
 *     returned Value has already been retained once; the caller must release it.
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
    char  *data;      /* always NUL-terminated, immutable */
} Str;

typedef struct Value Value;
typedef struct Cell Cell;
typedef struct Closure Closure;
typedef struct Module Module;
typedef struct Map Map;          /* opaque; implementation in hashmap.c */
typedef struct Proto Proto;      /* defined in bytecode.h */
struct NativeEntry;              /* defined in stdlib.h */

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
    Proto    *proto;          /* NULL for native functions */
    Cell    **upvals;
    int       nupvals;
    const struct NativeEntry *native;   /* non-NULL means one of the 146 library functions */
};

struct Module {
    int    rc;
    char  *name;
    Map   *exports;   /* read-only: writes happen only while the module initializes */
};

/* ---- Constructors ---- */
Value v_nil(void);
Value v_bool(bool b);
Value v_int(int64_t i);
Value v_float(double f);
Value v_str(const char *cstr);                 /* copies; on OOM type=V_NIL and as.s=NULL */
Value v_str_owned(Str *s);
Value v_list(List *l);
Value v_map(Map *m);
Value v_closure(Closure *fn);
Value v_module(Module *mod);

Str  *str_new(const char *bytes, size_t len_bytes);   /* rc=1, counts code points; NULL on failure */
Str  *str_from_cstr(const char *s);
Str  *str_concat(const Str *a, const Str *b);         /* new string */
bool  str_equals_cstr(const Str *s, const char *cstr);
bool  str_equals(const Str *a, const Str *b);

List *list_new(void);
List *list_new_cap(size_t cap);
void  list_retain(List *l);
void  list_release(List *l);
bool  list_push(List *l, Value v);                    /* takes over ownership of v */
bool  list_insert(List *l, size_t idx, Value v);      /* idx <= len */
Value list_remove_at(List *l, size_t idx);            /* already retained; caller releases */
void  list_clear(List *l);

Map   *map_new(void);
void   map_retain(Map *m);
void   map_release(Map *m);
size_t map_len(const Map *m);
bool   map_get(Map *m, const char *key, Value *out);  /* out already retained */
bool   map_set(Map *m, const char *key, Value v);     /* takes over v; old value released on overwrite */
bool   map_remove(Map *m, const char *key);
const char *map_key_at(const Map *m, size_t index);   /* insertion order; NULL out of range */
Value *map_val_at(Map *m, size_t index);              /* NULL out of range; not retained */
const char *map_nearest_key(const Map *m, const char *key); /* nearest edit distance <= 2, otherwise NULL */

Closure *closure_new(Proto *proto, int nupvals);
Closure *closure_new_native(const struct NativeEntry *entry);
void     closure_release(Closure *fn);
Module  *module_new(const char *name, Map *exports);  /* takes over exports */

/* ---- Lifecycle ---- */
void value_retain(Value v);
void value_release(Value v);

/* ---- Types and display ---- */
const char *vtype_name(VType t);                      /* "nil"/"bool"/... */
char *value_to_str(const Value *v);                   /* str() rules; strings unquoted; malloc */
char *value_inspect(const Value *v);                   /* internal container view; strings double-quoted; malloc */
bool  value_is_number(const Value *v);
double value_as_double(const Value *v);               /* caller guarantees a numeric value */

/* ---- Comparison ---- */
bool value_equal(const Value *a, const Value *b);     /* deep comparison, never fails */

#endif /* SIU_VALUE_H */
