#ifndef CF_JP_ALLOC_INTERNAL_H
#define CF_JP_ALLOC_INTERNAL_H

#include "jparser_alloc.h"

enum { JP_BUDDY_MAX_ORDER = 18, JP_BUDDY_ALLOCATED = 128, JP_BUDDY_INTERIOR = 255 };
#define JP_BUDDY_NONE UINT32_MAX

typedef struct JpArena {
    unsigned char *bytes;
    uint64_t *generations;
    unsigned char *tags;
    size_t capacity;
    size_t backing_bytes;
    size_t live_blocks;
    unsigned order;
    uint32_t free_mask;
    uint32_t heads[JP_BUDDY_MAX_ORDER + 1];
} JpArena;

struct JparserAllocator {
    JpArena arenas[JP_ALLOC_MAX_ARENAS];
    uint64_t available[JP_BUDDY_MAX_ORDER + 1];
    uint64_t active;
    uint64_t generation;
    size_t capacity_limit;
    size_t next_arena_bytes;
    size_t epoch_peak_bytes;
    JparserAllocatorStats stats;
};

void jp_buddy_refresh(JparserAllocator *pool, unsigned arena, uint32_t old_mask);
void jp_buddy_initialize(JpArena *arena);
void jp_buddy_take(JparserAllocator *pool, unsigned arena, unsigned order, JparserBlock *out);
void jp_buddy_release(JparserAllocator *pool, const JparserBlock *block);
const JpArena *jp_buddy_lookup(const JparserAllocator *pool, const JparserBlock *block);

#endif
