/* Siu generic dynamic array (allocated by element size). All out-of-bounds access must be checked. */
#include "array.h"

#include "common.h"

#include <stdlib.h>
#include <string.h>

void vec_init(Vec *v, size_t item_size) {
    v->items = NULL;
    v->len = 0;
    v->cap = 0;
    v->item_size = item_size == 0 ? 1 : item_size;
}

void vec_free(Vec *v) {
    if (v == NULL) {
        return;
    }
    siu_free(v->items);
    v->items = NULL;
    v->len = 0;
    v->cap = 0;
}

bool vec_reserve(Vec *v, size_t need) {
    if (need <= v->cap) {
        return true;
    }
    size_t ncap = v->cap == 0 ? 8 : v->cap;
    while (ncap < need) {
        size_t bigger = ncap * 2;
        if (bigger < ncap) {
            return false;
        }
        ncap = bigger;
    }
    void *ni = siu_realloc(v->items, ncap * v->item_size);
    if (ni == NULL) {
        return false;
    }
    v->items = ni;
    v->cap = ncap;
    return true;
}

void *vec_push_slot(Vec *v) {
    if (!vec_reserve(v, v->len + 1)) {
        return NULL;
    }
    void *slot = (char *)v->items + v->len * v->item_size;
    v->len++;
    return slot;
}

bool vec_push(Vec *v, const void *item) {
    void *slot = vec_push_slot(v);
    if (slot == NULL) {
        return false;
    }
    memcpy(slot, item, v->item_size);
    return true;
}

void *vec_at(Vec *v, size_t index) {
    if (index >= v->len) {
        return NULL;
    }
    return (char *)v->items + index * v->item_size;
}

bool vec_pop(Vec *v, void *out) {
    if (v->len == 0) {
        return false;
    }
    v->len--;
    if (out != NULL) {
        memcpy(out, (char *)v->items + v->len * v->item_size, v->item_size);
    }
    return true;
}

void vec_clear(Vec *v) {
    v->len = 0;
}
