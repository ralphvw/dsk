#ifndef FATHOM_CORE_ARENA_H
#define FATHOM_CORE_ARENA_H

#include "core/common.h"

/*
 * Bump allocator. Everything allocated from an arena is freed together,
 * which keeps lifetimes simple: one arena per frame, per request, per session.
 */
typedef struct arena_block arena_block;

typedef struct {
    arena_block *head;
    size_t block_size;
} arena;

typedef struct {
    arena_block *block;
    size_t used;
} arena_mark;

void arena_init(arena *a, size_t block_size);
void arena_free(arena *a);
/* Drop all allocations but keep the most recent block for reuse. */
void arena_reset(arena *a);

/* Returns zeroed memory. `align` must be a power of two. */
void *arena_alloc(arena *a, size_t size, size_t align);
void *arena_alloc_array(arena *a, size_t count, size_t size, size_t align);
char *arena_strndup(arena *a, const char *s, size_t n);

arena_mark arena_save(const arena *a);
void arena_rewind(arena *a, arena_mark mark);

#define arena_new(a, T, n) ((T *)arena_alloc_array((a), (n), sizeof(T), _Alignof(T)))

#endif
