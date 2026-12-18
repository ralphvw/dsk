#include "core/arena.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

struct arena_block {
    arena_block *prev;
    size_t cap;
    size_t used;
    unsigned char data[];
};

void arena_init(arena *a, size_t block_size) {
    a->head = NULL;
    a->block_size = block_size ? block_size : 64 * 1024;
}

static void free_chain(arena_block *b, arena_block *stop) {
    while (b && b != stop) {
        arena_block *prev = b->prev;
        free(b);
        b = prev;
    }
}

void arena_free(arena *a) {
    free_chain(a->head, NULL);
    a->head = NULL;
}

void arena_reset(arena *a) {
    if (!a->head) return;
    free_chain(a->head->prev, NULL);
    a->head->prev = NULL;
    a->head->used = 0;
}

static void *try_block(arena_block *b, size_t size, size_t align) {
    uintptr_t base = (uintptr_t)b->data;
    uintptr_t p = (base + b->used + (align - 1)) & ~(uintptr_t)(align - 1);
    if (p - base > b->cap || size > b->cap - (p - base)) return NULL;
    b->used = (size_t)(p - base) + size;
    return memset((void *)p, 0, size);
}

void *arena_alloc(arena *a, size_t size, size_t align) {
    assert(align && (align & (align - 1)) == 0);
    if (a->head) {
        void *p = try_block(a->head, size, align);
        if (p) return p;
    }
    if (size > SIZE_MAX - align - sizeof(arena_block)) die("arena allocation too large");
    size_t cap = MAX(a->block_size, size + align);
    arena_block *b = xmalloc(sizeof(*b) + cap);
    b->prev = a->head;
    b->cap = cap;
    b->used = 0;
    a->head = b;
    return try_block(b, size, align);
}

void *arena_alloc_array(arena *a, size_t count, size_t size, size_t align) {
    if (size && count > SIZE_MAX / size) die("arena allocation too large");
    return arena_alloc(a, count * size, align);
}

char *arena_strndup(arena *a, const char *s, size_t n) {
    char *p = arena_alloc(a, n + 1, 1);
    memcpy(p, s, n);
    return p;
}

arena_mark arena_save(const arena *a) {
    return (arena_mark){a->head, a->head ? a->head->used : 0};
}

void arena_rewind(arena *a, arena_mark mark) {
    free_chain(a->head, mark.block);
    a->head = mark.block;
    if (a->head) a->head->used = mark.used;
}
