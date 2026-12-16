#include "jp_alloc_internal.h"

#include <string.h>

typedef struct JpFreeLink {
    uint32_t next;
    uint32_t previous;
} JpFreeLink;

static JpFreeLink read_link(const JpArena *arena, uint32_t leaf) {
    JpFreeLink link;
    memcpy(&link, arena->bytes + (size_t)leaf * JP_ALLOC_MIN_BLOCK, sizeof(link));
    return link;
}

static void write_link(JpArena *arena, uint32_t leaf, JpFreeLink link) {
    memcpy(arena->bytes + (size_t)leaf * JP_ALLOC_MIN_BLOCK, &link, sizeof(link));
}

static void push_free(JpArena *arena, uint32_t leaf, unsigned order) {
    const uint32_t next = arena->heads[order];
    write_link(arena, leaf, (JpFreeLink){next, JP_BUDDY_NONE});
    if (next != JP_BUDDY_NONE) {
        JpFreeLink link = read_link(arena, next);
        link.previous = leaf;
        write_link(arena, next, link);
    }
    arena->heads[order] = leaf;
    arena->tags[leaf] = (unsigned char)order;
    arena->free_mask |= UINT32_C(1) << order;
}

static void remove_free(JpArena *arena, uint32_t leaf, unsigned order) {
    const JpFreeLink link = read_link(arena, leaf);
    if (link.previous == JP_BUDDY_NONE) {
        arena->heads[order] = link.next;
    } else {
        JpFreeLink previous = read_link(arena, link.previous);
        previous.next = link.next;
        write_link(arena, link.previous, previous);
    }
    if (link.next != JP_BUDDY_NONE) {
        JpFreeLink next = read_link(arena, link.next);
        next.previous = link.previous;
        write_link(arena, link.next, next);
    }
    if (arena->heads[order] == JP_BUDDY_NONE)
        arena->free_mask &= ~(UINT32_C(1) << order);
    arena->tags[leaf] = JP_BUDDY_INTERIOR;
}

void jp_buddy_refresh(JparserAllocator *pool, unsigned arena, uint32_t old_mask) {
    const uint32_t new_mask = pool->arenas[arena].free_mask;
    const int old_order = old_mask == 0 ? -1 : 31 - __builtin_clz(old_mask);
    const int new_order = new_mask == 0 ? -1 : 31 - __builtin_clz(new_mask);
    const uint64_t bit = UINT64_C(1) << arena;
    for (int order = old_order + 1; order <= new_order; ++order)
        pool->available[order] |= bit;
    for (int order = new_order + 1; order <= old_order; ++order)
        pool->available[order] &= ~bit;
}

void jp_buddy_initialize(JpArena *arena) {
    const size_t leaves = arena->capacity / JP_ALLOC_MIN_BLOCK;
    memset(arena->generations, 0, leaves * sizeof(uint64_t));
    memset(arena->tags, JP_BUDDY_INTERIOR, leaves);
    for (unsigned order = 0; order <= JP_BUDDY_MAX_ORDER; ++order)
        arena->heads[order] = JP_BUDDY_NONE;
    push_free(arena, 0, arena->order);
}

void jp_buddy_take(JparserAllocator *pool, unsigned arena_id, unsigned order, JparserBlock *out) {
    JpArena *arena = &pool->arenas[arena_id];
    const uint32_t old_mask = arena->free_mask;
    unsigned found = (unsigned)__builtin_ctz(old_mask & (UINT32_MAX << order));
    const uint32_t leaf = arena->heads[found];
    remove_free(arena, leaf, found);
    while (found > order) {
        --found;
        push_free(arena, leaf + (UINT32_C(1) << found), found);
        ++pool->stats.splits;
    }
    arena->tags[leaf] = (unsigned char)(JP_BUDDY_ALLOCATED | order);
    arena->generations[leaf] = ++pool->generation;
    ++arena->live_blocks;
    const size_t capacity = (size_t)JP_ALLOC_MIN_BLOCK << order;
    ++pool->stats.live_blocks;
    pool->stats.live_bytes += capacity;
    if (pool->stats.live_bytes > pool->stats.peak_live_bytes)
        pool->stats.peak_live_bytes = pool->stats.live_bytes;
    if (pool->stats.live_bytes > pool->epoch_peak_bytes)
        pool->epoch_peak_bytes = pool->stats.live_bytes;
    *out = (JparserBlock){pool, pool->generation, capacity, arena_id, leaf};
    jp_buddy_refresh(pool, arena_id, old_mask);
}

const JpArena *jp_buddy_lookup(const JparserAllocator *pool, const JparserBlock *block) {
    if (pool == NULL || block == NULL || block->owner != pool || block->generation == 0 ||
        block->arena >= JP_ALLOC_MAX_ARENAS)
        return NULL;
    const JpArena *arena = &pool->arenas[block->arena];
    if (arena->bytes == NULL || block->leaf >= arena->capacity / JP_ALLOC_MIN_BLOCK)
        return NULL;
    const unsigned tag = arena->tags[block->leaf];
    const unsigned order = tag & 127;
    if (!(tag & JP_BUDDY_ALLOCATED) || order > arena->order ||
        arena->generations[block->leaf] != block->generation ||
        block->capacity != ((size_t)JP_ALLOC_MIN_BLOCK << order))
        return NULL;
    return arena;
}

void jp_buddy_release(JparserAllocator *pool, const JparserBlock *block) {
    JpArena *arena = &pool->arenas[block->arena];
    const uint32_t old_mask = arena->free_mask;
    uint32_t leaf = block->leaf;
    unsigned order = arena->tags[leaf] & 127;
    arena->tags[leaf] = (unsigned char)order;
    --arena->live_blocks;
    --pool->stats.live_blocks;
    pool->stats.live_bytes -= block->capacity;
    while (order < arena->order) {
        const uint32_t buddy = leaf ^ (UINT32_C(1) << order);
        if (arena->tags[buddy] != order)
            break;
        remove_free(arena, buddy, order);
        arena->tags[leaf] = JP_BUDDY_INTERIOR;
        leaf &= ~(UINT32_C(1) << order);
        arena->tags[leaf] = (unsigned char)++order;
        ++pool->stats.merges;
    }
    push_free(arena, leaf, order);
    jp_buddy_refresh(pool, block->arena, old_mask);
}
