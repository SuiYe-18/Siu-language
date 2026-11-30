/* Siu 通用动态数组（按元素大小分配）。所有越界访问必须检查。 */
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
bool  vec_push(Vec *v, const void *item);            /* 拷贝 item */
void *vec_at(Vec *v, size_t index);                  /* 越界返回 NULL */
void *vec_push_slot(Vec *v);                         /* 预留一个槽并返回其地址，失败 NULL */
bool  vec_pop(Vec *v, void *out);
void  vec_clear(Vec *v);

#endif /* SIU_ARRAY_H */
