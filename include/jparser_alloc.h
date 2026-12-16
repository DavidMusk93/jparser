#ifndef CF_JPARSER_ALLOC_H
#define CF_JPARSER_ALLOC_H

#include "jparser.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    JP_ALLOC_MIN_BLOCK = 64,
    JP_ALLOC_BASE_ARENA = 65536,
    JP_ALLOC_MAX_BLOCK = 16 * 1024 * 1024,
    JP_ALLOC_MAX_ARENAS = 64
};

/* Opaque lease coordinates. Copying a lease does not create another owner.
 * Released copies are rejected by their generation while the pool is alive,
 * including after an arena slot has been reclaimed and recreated. */
typedef struct JparserBlock {
    JparserAllocator *owner;
    uint64_t generation;
    size_t capacity;
    uint32_t arena;
    uint32_t leaf;
} JparserBlock;

typedef struct JparserAllocatorStats {
    size_t reserved_bytes;
    size_t reserved_system_bytes;
    size_t live_bytes;
    size_t live_blocks;
    size_t peak_live_bytes;
    size_t cache_target_bytes;
    size_t arenas;
    uint64_t backing_allocations;
    uint64_t backing_releases;
    uint64_t reused_allocations;
    uint64_t splits;
    uint64_t merges;
} JparserAllocatorStats;

/* One explicitly owned pool per worker; allocator operations need external
 * serialization. No global pool, mutex, timer or environment configuration.
 * capacity_limit bounds payload capacity; stats include additional metadata.
 * Allowed range: BASE_ARENA through MAX_BLOCK * MAX_ARENAS. */
JparserStatus jparser_allocator_create(size_t capacity_limit, JparserAllocator **out);
JparserStatus jparser_allocator_acquire(JparserAllocator *pool, size_t bytes, JparserBlock *out);
void *jparser_allocator_data(const JparserAllocator *pool, const JparserBlock *block);
JparserStatus jparser_allocator_release(JparserAllocator *pool, JparserBlock *block);

/* Batch-boundary checkpoint: adapt the cache target to the recent live-byte
 * peak, shrinking at most by half per checkpoint. The target is soft: reclaim
 * the largest eligible empty arena only if remaining reserved >= target or
 * that arena itself > target. Otherwise retain fitting arena-granularity slack.
 * The payload budget stays hard; growth may evict any empty arena to make room.
 * Acquired blocks never move. Return the number of backing bytes released. */
size_t jparser_allocator_trim(JparserAllocator *pool);
JparserAllocatorStats jparser_allocator_stats(const JparserAllocator *pool);

/* BUSY leaves the pool intact when any lease (including a plan) is live.
 * On success all leases and the pool pointer become invalid. NULL is OK. */
JparserStatus jparser_allocator_destroy(JparserAllocator *pool);

#ifdef __cplusplus
}
#endif
#endif
