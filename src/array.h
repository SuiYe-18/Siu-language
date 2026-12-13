/* Siu generic dynamic array (allocated by element size). All out-of-bounds access must be checked. */
#ifndef SIU_ARRAY_H
#define SIU_ARRAY_H

#include <stddef.h>
#include <stdbool.h>

typedef struct Vec {
    void  *items;
    size_t len;
    size_t cap;
    size_t item_size;
} Vec;

void  vec_init(Vec *v, size_t item_size);
void  vec_free(Vec *v);
bool  vec_reserve(Vec *v, size_t need);
bool  vec_push(Vec *v, const void *item);            /* copies item */
void *vec_at(Vec *v, size_t index);                  /* out of bounds returns NULL */
void *vec_push_slot(Vec *v);                         /* reserve a slot and return its address; NULL on failure */
bool  vec_pop(Vec *v, void *out);
void  vec_clear(Vec *v);

#endif /* SIU_ARRAY_H */
