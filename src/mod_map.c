/* mod_map.c - map module (docs/04 §6, doc_row 71..80, 10 functions).
 *
 * Function list:
 *   71 keys 72 values 73 entries 74 has 75 get
 *   76 set 77 remove 78 merge 79 clear 80 from_entries
 * Convention: keys/values/entries follow insertion order; set/remove/clear are [in-place];
 * get on a missing key -> E0504 with a similar key suggestion.
 */
#include "stdlib.h"
#include "errors.h"

#include <stdint.h>

/* ------------------------------------------------------------------ */
/* 71 keys / 72 values / 73 entries                                    */
/* ------------------------------------------------------------------ */
static Status fn_keys(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Map *m;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate list");
    size_t n = map_len(m);
    for (size_t i = 0; i < n; i++) {
        const char *k = map_key_at(m, i);
        Value v = v_str(k ? k : "");
        if (v.type != V_STR || !list_push(out, v)) {
            value_release(v);
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to grow list");
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_values(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Map *m;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate list");
    size_t n = map_len(m);
    for (size_t i = 0; i < n; i++) {
        Value *vp = map_val_at(m, i);
        if (!vp) break;
        Value copy = *vp;
        value_retain(copy);
        if (!list_push(out, copy)) {
            value_release(copy);
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to grow list");
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

static Status fn_entries(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Map *m;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    List *out = list_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate list");
    size_t n = map_len(m);
    for (size_t i = 0; i < n; i++) {
        const char *k = map_key_at(m, i);
        Value *vp = map_val_at(m, i);
        if (!k || !vp) break;
        Map *e = map_new();
        if (!e) { list_release(out); return nat_raise(c, SIU_E9000, "failed to allocate map"); }
        Value kstr = v_str(k);
        if (kstr.type != V_STR || !map_set(e, "key", kstr)) {
            value_release(kstr);
            map_release(e);
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to allocate string");
        }
        Value val = *vp;
        value_retain(val);
        if (!map_set(e, "value", val)) {
            map_release(e); /* releasing e also releases key and val */
            list_release(out);
            return nat_raise(c, SIU_E9000, "map write failed");
        }
        if (!list_push(out, v_map(e))) {
            map_release(e);
            list_release(out);
            return nat_raise(c, SIU_E9000, "failed to grow list");
        }
    }
    nat_return(c, v_list(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 74 has / 75 get                                                     */
/* ------------------------------------------------------------------ */
static Status fn_has(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Map *m;
    Str *k;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &k) != SIU_OK) return SIU_ERR;
    Value v;
    bool ok = map_get(m, k->data, &v);
    if (ok) value_release(v);
    nat_return(c, v_bool(ok));
    return SIU_OK;
}

static Status fn_get(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Map *m;
    Str *k;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &k) != SIU_OK) return SIU_ERR;
    Value v;
    if (!map_get(m, k->data, &v)) {
        const char *near = map_nearest_key(m, k->data);
        if (near) {
            return nat_raise(c, SIU_E0504,
                             "map has no key \"%s\" (did you mean \"%s\"?)",
                             k->data, near);
        }
        return nat_raise(c, SIU_E0504, "map has no key \"%s\"", k->data);
    }
    nat_return(c, v); /* map_get already retained; ownership transfers */
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 76 set / 77 remove / 79 clear (in-place)                               */
/* ------------------------------------------------------------------ */
static Status fn_set(NativeCall *c) {
    if (nat_check_arity(c, 3, 3) != SIU_OK) return SIU_ERR;
    Map *m;
    Str *k;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &k) != SIU_OK) return SIU_ERR;
    Value v = c->argv[2]; /* argv borrowed: retaining is required before long-term storage in the map */
    value_retain(v);
    if (!map_set(m, k->data, v)) {
        value_release(v);
        return nat_raise(c, SIU_E9000, "map write failed");
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_remove(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Map *m;
    Str *k;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    if (nat_get_str(c, 1, &k) != SIU_OK) return SIU_ERR;
    bool existed = map_remove(m, k->data);
    nat_return(c, v_bool(existed));
    return SIU_OK;
}

static Status fn_clear(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Map *m;
    if (nat_get_map(c, 0, &m) != SIU_OK) return SIU_ERR;
    while (map_len(m) > 0) {
        const char *k = map_key_at(m, 0);
        if (!k) break;
        map_remove(m, k);
    }
    nat_return_nil(c);
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 78 merge(a, b) -> map (new map, b overrides a)                       */
/* ------------------------------------------------------------------ */
static Status copy_into(NativeCall *c, Map *dst, Map *src) {
    size_t n = map_len(src);
    for (size_t i = 0; i < n; i++) {
        const char *k = map_key_at(src, i);
        Value *vp = map_val_at(src, i);
        if (!k || !vp) return nat_raise(c, SIU_E9000, "map iteration failed");
        Value v = *vp;
        value_retain(v);
        if (!map_set(dst, k, v)) {
            value_release(v);
            return nat_raise(c, SIU_E9000, "map write failed");
        }
    }
    return SIU_OK;
}

static Status fn_merge(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    Map *a, *b;
    if (nat_get_map(c, 0, &a) != SIU_OK) return SIU_ERR;
    if (nat_get_map(c, 1, &b) != SIU_OK) return SIU_ERR;
    Map *out = map_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate map");
    if (copy_into(c, out, a) != SIU_OK) { map_release(out); return SIU_ERR; }
    if (copy_into(c, out, b) != SIU_OK) { map_release(out); return SIU_ERR; }
    nat_return(c, v_map(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* 80 from_entries(list) -> map                                        */
/* ------------------------------------------------------------------ */
static Status fn_from_entries(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    List *l;
    if (nat_get_list(c, 0, &l) != SIU_OK) return SIU_ERR;
    Map *out = map_new();
    if (!out) return nat_raise(c, SIU_E9000, "failed to allocate map");

    for (size_t i = 0; i < l->len; i++) {
        const Value *e = &l->items[i];
        if (e->type != V_MAP) {
            map_release(out);
            return nat_raise(c, SIU_E0515,
                             "map.from_entries: item %d must be a map, got %s",
                             (int)i, vtype_name(e->type));
        }
        Value kstr;
        if (!map_get(e->as.m, "key", &kstr)) {
            map_release(out);
            return nat_raise(c, SIU_E0515,
                             "map.from_entries: item %d is missing the str field \"key\"",
                             (int)i);
        }
        if (kstr.type != V_STR) {
            value_release(kstr);
            map_release(out);
            return nat_raise(c, SIU_E0515,
                             "map.from_entries: item %d's \"key\" must be a str, got %s",
                             (int)i, vtype_name(kstr.type));
        }
        Value val;
        if (!map_get(e->as.m, "value", &val)) {
            value_release(kstr);
            map_release(out);
            return nat_raise(c, SIU_E0515,
                             "map.from_entries: item %d is missing the field \"value\"",
                             (int)i);
        }
        if (!map_set(out, kstr.as.s->data, val)) { /* takes over val */
            value_release(kstr);
            value_release(val);
            map_release(out);
            return nat_raise(c, SIU_E9000, "map write failed");
        }
        value_release(kstr);
    }
    nat_return(c, v_map(out));
    return SIU_OK;
}

/* ------------------------------------------------------------------ */
/* Registry                                                              */
/* ------------------------------------------------------------------ */
static const NativeEntry entries[] = {
    {"map", "keys",        fn_keys,        1, 1, false, "keys(m) -> list<str>",          "list<str>", "raise:SIU-E0515", false, 71},
    {"map", "values",      fn_values,      1, 1, false, "values(m) -> list",             "list",      "raise:SIU-E0515", false, 72},
    {"map", "entries",     fn_entries,     1, 1, false, "entries(m) -> list<map>",       "list<map>", "raise:SIU-E0515", false, 73},
    {"map", "has",         fn_has,         2, 2, false, "has(m, k) -> bool",             "bool",      "raise:SIU-E0515", false, 74},
    {"map", "get",         fn_get,         2, 2, false, "get(m, k) -> value",            "value",     "raise:SIU-E0504", false, 75},
    {"map", "set",         fn_set,         3, 3, false, "set(m, k, v) -> nil",           "nil",       "raise:SIU-E0515", true,  76},
    {"map", "remove",      fn_remove,      2, 2, false, "remove(m, k) -> bool",          "bool",      "raise:SIU-E0515", true,  77},
    {"map", "merge",       fn_merge,       2, 2, false, "merge(a, b) -> map",            "map",       "raise:SIU-E0515", false, 78},
    {"map", "clear",       fn_clear,       1, 1, false, "clear(m) -> nil",               "nil",       "raise:SIU-E0515", true,  79},
    {"map", "from_entries",fn_from_entries,1, 1, false, "from_entries(list) -> map",     "map",       "raise:SIU-E0515", false, 80},
};

size_t mod_map_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof(entries) / sizeof(entries[0]);
}
