#ifndef DSK_CORE_VEC_H
#define DSK_CORE_VEC_H

#include "core/common.h"

#include <stdlib.h>

/*
 * A typed growable array. Declare one per element type at file scope (or in a
 * header), then use the generated functions:
 *
 *   VEC_DECLARE(op_vec, op);
 *   op_vec ops = {0};
 *   op *o = op_vec_add(&ops);       // zeroed slot
 *   op_vec_push(&ops, (op){...});
 *   op_vec_free(&ops);
 */
#define VEC_DECLARE(Name, T)                                                                       \
    typedef struct {                                                                               \
        T *items;                                                                                  \
        size_t n, cap;                                                                             \
    } Name;                                                                                        \
                                                                                                   \
    static inline DSK_MAYBE_UNUSED void Name##_reserve(Name *v, size_t need) {                     \
        ARRAY_GROW(v->items, v->cap, need);                                                        \
    }                                                                                              \
                                                                                                   \
    static inline DSK_MAYBE_UNUSED T *Name##_add(Name *v) {                                        \
        ARRAY_GROW(v->items, v->cap, v->n + 1);                                                    \
        T *slot = &v->items[v->n++];                                                               \
        *slot = (T){0};                                                                            \
        return slot;                                                                               \
    }                                                                                              \
                                                                                                   \
    static inline DSK_MAYBE_UNUSED void Name##_push(Name *v, T value) {                            \
        ARRAY_GROW(v->items, v->cap, v->n + 1);                                                    \
        v->items[v->n++] = value;                                                                  \
    }                                                                                              \
                                                                                                   \
    static inline DSK_MAYBE_UNUSED void Name##_clear(Name *v) {                                    \
        v->n = 0;                                                                                  \
    }                                                                                              \
                                                                                                   \
    static inline DSK_MAYBE_UNUSED void Name##_free(Name *v) {                                     \
        free(v->items);                                                                            \
        *v = (Name){0};                                                                            \
    }                                                                                              \
    typedef Name Name

#endif
