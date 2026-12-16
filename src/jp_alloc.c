#include "jp_alloc_internal.h"

#include <stdlib.h>
#include <string.h>

static unsigned block_order(size_t bytes) {
    unsigned order = 0;
    for (size_t capacity = JP_ALLOC_MIN_BLOCK; capacity < bytes; capacity *= 2)
        ++order;
    return order;
}

static size_t ceil_power_two(size_t bytes) {
    size_t rounded = JP_ALLOC_BASE_ARENA;
    while (rounded < bytes)
        rounded *= 2;
    return rounded;
}

static size_t discard_arena(JparserAllocator *pool, unsigned id) {
    JpArena *arena = &pool->arenas[id];
    const uint32_t old_mask = arena->free_mask;
    const size_t backing = arena->backing_bytes;
    pool->stats.reserved_bytes -= arena->capacity;
    pool->stats.reserved_system_bytes -= backing;
    --pool->stats.arenas;
    ++pool->stats.backing_releases;
    free(arena->bytes);
    *arena = (JpArena){0};
    pool->active &= ~(UINT64_C(1) << id);
    jp_buddy_refresh(pool, id, old_mask);
    return backing;
}

static int largest_idle(const JparserAllocator *pool, size_t target) {
    int selected = -1;
    size_t largest = 0;
    for (unsigned id = 0; id < JP_ALLOC_MAX_ARENAS; ++id) {
        const JpArena *arena = &pool->arenas[id];
        if (arena->bytes != NULL && arena->live_blocks == 0 &&
            (arena->capacity > target || pool->stats.reserved_bytes - arena->capacity >= target) &&
            arena->capacity > largest) {
            selected = (int)id;
            largest = arena->capacity;
        }
    }
    return selected;
}

static JparserStatus grow(JparserAllocator *pool, size_t required) {
    size_t capacity = pool->next_arena_bytes;
    if (capacity < required)
        capacity = required;
    while (pool->capacity_limit - pool->stats.reserved_bytes < capacity ||
           pool->active == UINT64_MAX) {
        const int idle = largest_idle(pool, 0);
        if (idle < 0)
            break;
        discard_arena(pool, (unsigned)idle);
    }
    const size_t room = pool->capacity_limit - pool->stats.reserved_bytes;
    while (capacity > room && capacity > JP_ALLOC_BASE_ARENA)
        capacity /= 2;
    if (capacity < required || capacity > room || pool->active == UINT64_MAX)
        return JP_ALLOCATOR_LIMIT;
    const unsigned id = (unsigned)__builtin_ctzll(~pool->active);
    const size_t leaves = capacity / JP_ALLOC_MIN_BLOCK;
    const size_t backing = (capacity + leaves * (sizeof(uint64_t) + 1) + 63) & ~(size_t)63;
    unsigned char *bytes = aligned_alloc(64, backing);
    if (bytes == NULL)
        return JP_NO_MEMORY;
    JpArena arena = {.bytes = bytes,
                     .generations = (uint64_t *)(bytes + capacity),
                     .tags = bytes + capacity + leaves * sizeof(uint64_t),
                     .capacity = capacity,
                     .backing_bytes = backing,
                     .order = block_order(capacity)};
    jp_buddy_initialize(&arena);
    pool->arenas[id] = arena;
    pool->active |= UINT64_C(1) << id;
    pool->stats.reserved_bytes += capacity;
    pool->stats.reserved_system_bytes += backing;
    ++pool->stats.arenas;
    ++pool->stats.backing_allocations;
    pool->next_arena_bytes = capacity < JP_ALLOC_MAX_BLOCK ? capacity * 2 : capacity;
    jp_buddy_refresh(pool, id, 0);
    return JP_OK;
}

JparserStatus jparser_allocator_create(size_t capacity_limit, JparserAllocator **out) {
    if (out == NULL)
        return JP_ARGUMENT;
    *out = NULL;
    if (capacity_limit < JP_ALLOC_BASE_ARENA ||
        capacity_limit > (size_t)JP_ALLOC_MAX_BLOCK * JP_ALLOC_MAX_ARENAS)
        return JP_ARGUMENT;
    JparserAllocator *pool = calloc(1, sizeof(*pool));
    if (pool == NULL)
        return JP_NO_MEMORY;
    pool->capacity_limit = capacity_limit;
    pool->next_arena_bytes = JP_ALLOC_BASE_ARENA;
    pool->stats.cache_target_bytes = JP_ALLOC_BASE_ARENA;
    pool->stats.reserved_system_bytes = sizeof(*pool);
    *out = pool;
    return JP_OK;
}

JparserStatus jparser_allocator_acquire(JparserAllocator *pool, size_t bytes, JparserBlock *out) {
    if (out == NULL)
        return JP_ARGUMENT;
    *out = (JparserBlock){0};
    if (pool == NULL || bytes == 0)
        return JP_ARGUMENT;
    if (bytes > JP_ALLOC_MAX_BLOCK || pool->generation == UINT64_MAX)
        return JP_ALLOCATOR_LIMIT;
    const unsigned order = block_order(bytes);
    if (pool->available[order] == 0) {
        JparserStatus status = grow(pool, (size_t)JP_ALLOC_MIN_BLOCK << order);
        if (status != JP_OK)
            return status;
    } else {
        ++pool->stats.reused_allocations;
    }
    const unsigned id = (unsigned)__builtin_ctzll(pool->available[order]);
    jp_buddy_take(pool, id, order, out);
    return JP_OK;
}

void *jparser_allocator_data(const JparserAllocator *pool, const JparserBlock *block) {
    const JpArena *arena = jp_buddy_lookup(pool, block);
    return arena == NULL ? NULL : arena->bytes + (size_t)block->leaf * JP_ALLOC_MIN_BLOCK;
}

JparserStatus jparser_allocator_release(JparserAllocator *pool, JparserBlock *block) {
    if (jp_buddy_lookup(pool, block) == NULL)
        return JP_ARGUMENT;
    const JparserBlock saved = *block;
    *block = (JparserBlock){0};
    jp_buddy_release(pool, &saved);
    return JP_OK;
}

size_t jparser_allocator_trim(JparserAllocator *pool) {
    if (pool == NULL)
        return 0;
    size_t desired = ceil_power_two(pool->epoch_peak_bytes);
    if (desired > pool->capacity_limit)
        desired = pool->capacity_limit;
    const size_t half = pool->stats.cache_target_bytes / 2;
    if (desired < half)
        desired = half;
    pool->stats.cache_target_bytes = desired;
    pool->epoch_peak_bytes = pool->stats.live_bytes;
    pool->next_arena_bytes = desired > JP_ALLOC_MAX_BLOCK ? JP_ALLOC_MAX_BLOCK : desired;
    /* Non-power-of-two capacity limits must not become arena sizes. */
    size_t next = JP_ALLOC_BASE_ARENA;
    while (next <= pool->next_arena_bytes / 2)
        next *= 2;
    pool->next_arena_bytes = next;
    size_t released = 0;
    while (pool->stats.reserved_bytes > desired) {
        const int idle = largest_idle(pool, desired);
        if (idle < 0)
            break;
        released += discard_arena(pool, (unsigned)idle);
    }
    return released;
}

JparserAllocatorStats jparser_allocator_stats(const JparserAllocator *pool) {
    return pool == NULL ? (JparserAllocatorStats){0} : pool->stats;
}

JparserStatus jparser_allocator_destroy(JparserAllocator *pool) {
    if (pool == NULL)
        return JP_OK;
    if (pool->stats.live_blocks != 0)
        return JP_BUSY;
    for (unsigned id = 0; id < JP_ALLOC_MAX_ARENAS; ++id)
        if (pool->arenas[id].bytes != NULL)
            free(pool->arenas[id].bytes);
    free(pool);
    return JP_OK;
}
