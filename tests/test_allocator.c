#include "jparser_alloc.h"

#ifdef JP_TEST_ALLOC_FAILURE
/* Only the separately compiled test target redirects allocator backing calls. */
#undef aligned_alloc
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#ifdef JP_TEST_ALLOC_FAILURE
static int fail_backing;
static unsigned backing_failures;

void *jp_test_aligned_alloc(size_t alignment, size_t size) {
    if (fail_backing) {
        fail_backing = 0;
        ++backing_failures;
        return NULL;
    }
    return aligned_alloc(alignment, size);
}
#endif

static JparserAllocator *make_pool(size_t limit) {
    JparserAllocator *pool = NULL;
    CHECK(jparser_allocator_create(limit, &pool) == JP_OK);
    return pool;
}

static void split_merge_and_reuse(void) {
    JparserAllocator *pool = make_pool(JP_ALLOC_BASE_ARENA);
    JparserBlock blocks[4];
    for (size_t i = 0; i < 4; ++i) {
        CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA / 4, &blocks[i]) == JP_OK);
        unsigned char *data = jparser_allocator_data(pool, &blocks[i]);
        CHECK(data != NULL && (uintptr_t)data % 64 == 0);
        memset(data, (int)(i + 1), blocks[i].capacity);
        for (size_t j = 0; j < i; ++j)
            CHECK(data != jparser_allocator_data(pool, &blocks[j]));
    }
    JparserBlock extra;
    CHECK(jparser_allocator_acquire(pool, 1, &extra) == JP_ALLOCATOR_LIMIT);
    CHECK(jparser_allocator_destroy(pool) == JP_BUSY);
    CHECK(jparser_allocator_release(pool, &blocks[0]) == JP_OK);
    CHECK(jparser_allocator_release(pool, &blocks[2]) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA / 2, &extra) == JP_ALLOCATOR_LIMIT);
    CHECK(((unsigned char *)jparser_allocator_data(pool, &blocks[1]))[1024] == 2);
    CHECK(jparser_allocator_release(pool, &blocks[1]) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA / 2, &extra) == JP_OK);
    CHECK(jparser_allocator_stats(pool).backing_allocations == 1);
    CHECK(jparser_allocator_release(pool, &extra) == JP_OK);
    CHECK(jparser_allocator_release(pool, &blocks[3]) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &extra) == JP_OK);
    CHECK(jparser_allocator_stats(pool).live_bytes == JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_release(pool, &extra) == JP_OK);
    CHECK(jparser_allocator_stats(pool).merges > 0);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

/* The stale-release trace is also replayed from the bounded ownership model. */
static void stale_lease_does_not_release_current_owner(void) {
    JparserAllocator *pool = make_pool(JP_ALLOC_BASE_ARENA);
    JparserBlock first, second;
    CHECK(jparser_allocator_acquire(pool, 64, &first) == JP_OK);
    JparserBlock stale = first;
    CHECK(jparser_allocator_release(pool, &first) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 64, &second) == JP_OK);
    CHECK(stale.arena == second.arena && stale.leaf == second.leaf);
    CHECK(stale.generation != second.generation);
    CHECK(jparser_allocator_data(pool, &stale) == NULL);
    CHECK(jparser_allocator_release(pool, &stale) == JP_ARGUMENT);
    CHECK(jparser_allocator_stats(pool).live_blocks == 1);
    memset(jparser_allocator_data(pool, &second), 0x5a, second.capacity);
    CHECK(jparser_allocator_release(pool, &second) == JP_OK);
    CHECK(jparser_allocator_release(pool, &second) == JP_ARGUMENT);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void adaptive_cache_and_live_storage(void) {
    JparserAllocator *pool = make_pool(16 * JP_ALLOC_BASE_ARENA);
    JparserBlock blocks[8];
    for (size_t i = 0; i < 8; ++i) {
        CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &blocks[i]) == JP_OK);
        memset(jparser_allocator_data(pool, &blocks[i]), (int)(i + 11), blocks[i].capacity);
    }
    JparserAllocatorStats stats = jparser_allocator_stats(pool);
    CHECK(stats.arenas > 1 && stats.reserved_bytes <= 16 * JP_ALLOC_BASE_ARENA);
    CHECK(stats.reserved_system_bytes > stats.reserved_bytes);
    CHECK(stats.peak_live_bytes == 8 * JP_ALLOC_BASE_ARENA);
    void *held = jparser_allocator_data(pool, &blocks[0]);
    for (size_t i = 1; i < 8; ++i)
        CHECK(jparser_allocator_release(pool, &blocks[i]) == JP_OK);
    jparser_allocator_trim(pool);
    for (unsigned i = 0; i < 8; ++i)
        jparser_allocator_trim(pool);
    CHECK(jparser_allocator_data(pool, &blocks[0]) == held);
    CHECK(((unsigned char *)held)[JP_ALLOC_BASE_ARENA - 1] == 11);
    CHECK(jparser_allocator_stats(pool).live_blocks == 1);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_release(pool, &blocks[0]) == JP_OK);
    const uint64_t previous_allocations = jparser_allocator_stats(pool).backing_allocations;
    for (unsigned i = 0; i < 20000; ++i) {
        JparserBlock block;
        CHECK(jparser_allocator_acquire(pool, 100 + i % 4000, &block) == JP_OK);
        CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    }
    CHECK(jparser_allocator_stats(pool).backing_allocations == previous_allocations);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void steady_batches_retain_fitting_cache(void) {
    JparserAllocator *pool = make_pool(2 * JP_ALLOC_MAX_BLOCK);
    const JparserKey key = {(const unsigned char *)"a", 1};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create_in(pool, &key, 1, &plan) == JP_OK);
    CHECK(jparser_plan_bytes(plan) < JP_ALLOC_BASE_ARENA);
    uint64_t warm_allocations = 0;
    for (unsigned batch = 0; batch < 5; ++batch) {
        JparserBlock input;
        CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &input) == JP_OK);
        unsigned char *bytes = jparser_allocator_data(pool, &input);
        CHECK(bytes != NULL);
        memset(bytes, ' ', input.capacity);
        memcpy(bytes, "{\"a\":1}", 7);
        JparserHit hit;
        JparserResult result = jparser_project(plan, bytes, input.capacity, &hit, 1);
        CHECK(result.status == JP_OK && result.match_count == 1);
        CHECK(jparser_allocator_release(pool, &input) == JP_OK);
        if (batch == 0)
            warm_allocations = jparser_allocator_stats(pool).backing_allocations;
        jparser_allocator_trim(pool);
        const JparserAllocatorStats stats = jparser_allocator_stats(pool);
        fprintf(stderr, "steady batch=%u backing_allocations=%llu reserved=%zu target=%zu\n", batch,
                (unsigned long long)stats.backing_allocations, stats.reserved_bytes,
                stats.cache_target_bytes);
        CHECK(stats.live_blocks == 1 && stats.live_bytes == jparser_plan_bytes(plan));
        CHECK(stats.reserved_bytes <= 2 * JP_ALLOC_MAX_BLOCK);
    }
    CHECK(jparser_allocator_stats(pool).backing_allocations == warm_allocations);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 3 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).cache_target_bytes == 2 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_trim(pool) > 0);
    CHECK(jparser_allocator_stats(pool).cache_target_bytes == JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == JP_ALLOC_BASE_ARENA);
    JparserHit hit;
    CHECK(jparser_project(plan, "{\"a\":1}", 7, &hit, 1).status == JP_OK);
    jparser_plan_destroy(plan);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void pool_plan_and_foreign_handles(void) {
    JparserAllocator *pool = make_pool(8 * JP_ALLOC_BASE_ARENA);
    JparserAllocator *foreign = make_pool(JP_ALLOC_BASE_ARENA);
    JparserBlock block;
    CHECK(jparser_allocator_acquire(pool, 256, &block) == JP_OK);
    CHECK(jparser_allocator_release(foreign, &block) == JP_ARGUMENT);
    CHECK(jparser_allocator_data(foreign, &block) == NULL);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    const JparserKey keys[] = {{(const unsigned char *)"a", 1}, {(const unsigned char *)"b", 1}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create_in(pool, keys, 2, &plan) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_BUSY);
    JparserHit hits[2];
    const char *bad = "{\"a\":1,\"b\":2,\"skip\":\"\\q\"}";
    CHECK(jparser_project(plan, bad, strlen(bad), hits, 2).status == JP_INVALID_JSON);
    const char *input = "{\"b\":2,\"a\":1}";
    JparserResult result = jparser_project(plan, input, strlen(input), hits, 2);
    CHECK(result.status == JP_OK && result.match_count == 2 && !result.monotone);
    jparser_allocator_trim(pool);
    CHECK(jparser_project(plan, input, strlen(input), hits, 2).status == JP_OK);
    jparser_plan_destroy(plan);
    const JparserKey duplicate[] = {{(const unsigned char *)"x", 1},
                                    {(const unsigned char *)"x", 1}};
    CHECK(jparser_plan_create_in(pool, duplicate, 2, &plan) == JP_DUPLICATE_QUERY);
    CHECK(plan == NULL && jparser_allocator_stats(pool).live_blocks == 0);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
    CHECK(jparser_allocator_destroy(foreign) == JP_OK);
}

static void trim_does_not_reclaim_a_larger_live_arena(void) {
    JparserAllocator *pool = make_pool(3 * JP_ALLOC_BASE_ARENA);
    JparserBlock blocks[3];
    for (unsigned i = 0; i < 3; ++i)
        CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA / 2, &blocks[i]) == JP_OK);
    memset(jparser_allocator_data(pool, &blocks[2]), 0x3b, blocks[2].capacity);
    CHECK(jparser_allocator_release(pool, &blocks[0]) == JP_OK);
    CHECK(jparser_allocator_release(pool, &blocks[1]) == JP_OK);
    jparser_allocator_trim(pool);
    CHECK(jparser_allocator_data(pool, &blocks[2]) != NULL);
    CHECK(((unsigned char *)jparser_allocator_data(pool, &blocks[2]))[100] == 0x3b);
    CHECK(jparser_allocator_stats(pool).live_bytes == JP_ALLOC_BASE_ARENA / 2);
    CHECK(jparser_allocator_release(pool, &blocks[2]) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void randomized_lifetimes(void) {
    JparserAllocator *pool = make_pool(16 * JP_ALLOC_BASE_ARENA);
    JparserBlock blocks[64] = {0};
    uint32_t random = 0x32e57a19;
    for (unsigned step = 0; step < 12000; ++step) {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        const unsigned slot = random & 63;
        if (blocks[slot].generation != 0) {
            unsigned char *bytes = jparser_allocator_data(pool, &blocks[slot]);
            CHECK(bytes != NULL);
            for (size_t i = 0; i < blocks[slot].capacity; ++i)
                CHECK(bytes[i] == slot + 1);
            JparserBlock stale = blocks[slot];
            CHECK(jparser_allocator_release(pool, &blocks[slot]) == JP_OK);
            CHECK(jparser_allocator_release(pool, &stale) == JP_ARGUMENT);
        } else {
            JparserStatus status =
                jparser_allocator_acquire(pool, 1 + (random >> 8) % 131072, &blocks[slot]);
            CHECK(status == JP_OK || status == JP_ALLOCATOR_LIMIT);
            if (status == JP_OK)
                memset(jparser_allocator_data(pool, &blocks[slot]), (int)slot + 1,
                       blocks[slot].capacity);
        }
        if (step % 67 == 0)
            jparser_allocator_trim(pool);
        size_t live_bytes = 0, live_blocks = 0;
        for (unsigned i = 0; i < 64; ++i) {
            if (blocks[i].generation != 0) {
                live_bytes += blocks[i].capacity;
                ++live_blocks;
                CHECK(jparser_allocator_data(pool, &blocks[i]) != NULL);
            }
        }
        JparserAllocatorStats stats = jparser_allocator_stats(pool);
        CHECK(stats.live_bytes == live_bytes && stats.live_blocks == live_blocks);
        CHECK(stats.reserved_bytes <= 16 * JP_ALLOC_BASE_ARENA);
    }
    for (unsigned i = 0; i < 64; ++i)
        if (blocks[i].generation != 0)
            CHECK(jparser_allocator_release(pool, &blocks[i]) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void allocation_limits_and_reclaimed_slots(void) {
    JparserAllocator *pool = NULL;
    CHECK(jparser_allocator_create(1, &pool) == JP_ARGUMENT && pool == NULL);
    CHECK(jparser_allocator_create(SIZE_MAX, &pool) == JP_ARGUMENT && pool == NULL);
    pool = make_pool(JP_ALLOC_MAX_BLOCK);
    JparserBlock block;
    CHECK(jparser_allocator_acquire(pool, 0, &block) == JP_ARGUMENT);
    CHECK(jparser_allocator_acquire(pool, SIZE_MAX, &block) == JP_ALLOCATOR_LIMIT);
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_MAX_BLOCK, &block) == JP_OK);
    JparserBlock stale = block;
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    for (unsigned i = 0; i < 12; ++i)
        jparser_allocator_trim(pool);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 0);
    CHECK(jparser_allocator_acquire(pool, 1, &block) == JP_OK);
    CHECK(jparser_allocator_release(pool, &stale) == JP_ARGUMENT);
    JparserBlock invalid = block;
    invalid.leaf = UINT32_MAX;
    CHECK(jparser_allocator_data(pool, &invalid) == NULL);
    invalid = block;
    invalid.capacity = 0;
    CHECK(jparser_allocator_release(pool, &invalid) == JP_ARGUMENT);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void same_capacity_recreated_arena_rejects_stale_lease(void) {
    JparserAllocator *pool = make_pool(2 * JP_ALLOC_BASE_ARENA);
    JparserBlock first, replacement;
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &first) == JP_OK);
    JparserBlock stale = first;
    CHECK(jparser_allocator_release(pool, &first) == JP_OK);
    jparser_allocator_trim(pool);
    CHECK(jparser_allocator_trim(pool) > 0);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 0);
    CHECK(jparser_allocator_stats(pool).arenas == 0);
    CHECK(jparser_allocator_stats(pool).backing_releases == 1);
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &replacement) == JP_OK);
    CHECK(stale.owner == replacement.owner && stale.arena == replacement.arena);
    CHECK(stale.leaf == replacement.leaf && stale.capacity == replacement.capacity);
    CHECK(stale.generation != replacement.generation);
    unsigned char *bytes = jparser_allocator_data(pool, &replacement);
    CHECK(bytes != NULL);
    memset(bytes, 0x6d, replacement.capacity);
    const JparserAllocatorStats before = jparser_allocator_stats(pool);
    CHECK(jparser_allocator_data(pool, &stale) == NULL);
    CHECK(jparser_allocator_release(pool, &stale) == JP_ARGUMENT);
    JparserBlock interior = replacement;
    ++interior.leaf;
    CHECK(interior.leaf < replacement.capacity / JP_ALLOC_MIN_BLOCK);
    CHECK(jparser_allocator_data(pool, &interior) == NULL);
    CHECK(jparser_allocator_release(pool, &interior) == JP_ARGUMENT);
    const JparserAllocatorStats after = jparser_allocator_stats(pool);
    CHECK(after.live_blocks == 1 && after.live_bytes == replacement.capacity);
    CHECK(after.reserved_bytes == before.reserved_bytes);
    CHECK(after.reserved_system_bytes == before.reserved_system_bytes);
    CHECK(after.backing_allocations == 2 && after.backing_releases == 1);
    CHECK(after.reused_allocations == before.reused_allocations);
    CHECK(after.splits == before.splits && after.merges == before.merges);
    CHECK(after.peak_live_bytes == before.peak_live_bytes);
    CHECK(jparser_allocator_data(pool, &replacement) == bytes);
    for (size_t i = 0; i < replacement.capacity; ++i)
        CHECK(bytes[i] == 0x6d);
    CHECK(jparser_allocator_destroy(pool) == JP_BUSY);
    CHECK(jparser_allocator_release(pool, &replacement) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void trim_selects_largest_eligible_arena(void) {
    JparserAllocator *pool = make_pool(3 * JP_ALLOC_BASE_ARENA);
    JparserBlock block;
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &block) == JP_OK);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &block) == JP_OK);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 3 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_trim(pool) > 0);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 2 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).arenas == 1);
    CHECK(jparser_allocator_stats(pool).backing_releases == 1);
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &block) == JP_OK);
    CHECK(jparser_allocator_stats(pool).backing_allocations == 2);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

static void non_power_budget_clamp_and_regrowth(void) {
    const size_t budget = 3 * JP_ALLOC_BASE_ARENA;
    JparserAllocator *pool = make_pool(budget);
    JparserBlock held, large;
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &held) == JP_OK);
    unsigned char *bytes = jparser_allocator_data(pool, &held);
    CHECK(bytes != NULL);
    memset(bytes, 0x27, held.capacity);
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &large) == JP_OK);
    CHECK(jparser_allocator_stats(pool).live_bytes == budget);
    CHECK(jparser_allocator_trim(pool) == 0);
    CHECK(jparser_allocator_stats(pool).cache_target_bytes == budget);
    CHECK(jparser_allocator_release(pool, &large) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &large) == JP_OK);
    CHECK(large.capacity == 2 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).backing_allocations == 2);
    CHECK(jparser_allocator_release(pool, &large) == JP_OK);
    CHECK(jparser_allocator_trim(pool) == 0);
    CHECK(jparser_allocator_trim(pool) > 0);
    CHECK(jparser_allocator_stats(pool).cache_target_bytes == budget / 2);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == JP_ALLOC_BASE_ARENA);
    /* A 64 KiB request must grow a 64 KiB arena, not the 96 KiB soft target. */
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &large) == JP_OK);
    CHECK(large.capacity == JP_ALLOC_BASE_ARENA);
    CHECK((large.capacity & (large.capacity - 1)) == 0);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 2 * JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).backing_allocations == 3);
    JparserBlock tail;
    CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &tail) == JP_OK);
    CHECK(tail.capacity == JP_ALLOC_BASE_ARENA);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == budget);
    CHECK(jparser_allocator_stats(pool).backing_allocations == 4);
    CHECK(jparser_allocator_stats(pool).live_bytes == budget);
    CHECK(jparser_allocator_data(pool, &held) == bytes);
    for (size_t i = 0; i < held.capacity; ++i)
        CHECK(bytes[i] == 0x27);
    CHECK(jparser_allocator_release(pool, &tail) == JP_OK);
    CHECK(jparser_allocator_release(pool, &large) == JP_OK);
    CHECK(jparser_allocator_release(pool, &held) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

#ifdef JP_TEST_ALLOC_FAILURE
static void oom_after_idle_eviction(void) {
    for (unsigned plan_failure = 0; plan_failure < 2; ++plan_failure) {
        JparserAllocator *pool = make_pool(4 * JP_ALLOC_BASE_ARENA);
        const size_t control_bytes = jparser_allocator_stats(pool).reserved_system_bytes;
        JparserBlock cached, live;
        CHECK(jparser_allocator_acquire(pool, JP_ALLOC_BASE_ARENA, &cached) == JP_OK);
        const size_t cached_backing =
            jparser_allocator_stats(pool).reserved_system_bytes - control_bytes;
        const JparserKey key = {(const unsigned char *)"a", 1};
        JparserPlan *plan = NULL;
        CHECK(jparser_plan_create_in(pool, &key, 1, &plan) == JP_OK);
        CHECK(jparser_allocator_acquire(pool, 16384, &live) == JP_OK);
        unsigned char *bytes = jparser_allocator_data(pool, &live);
        CHECK(bytes != NULL);
        memset(bytes, ' ', live.capacity);
        memcpy(bytes, "{\"a\":1}", 7);
        CHECK(jparser_allocator_release(pool, &cached) == JP_OK);
        const JparserAllocatorStats before = jparser_allocator_stats(pool);
        CHECK(before.reserved_bytes == 3 * JP_ALLOC_BASE_ARENA && before.arenas == 2);
        CHECK(before.live_blocks == 2);
        unsigned char key_bytes[JP_MAX_KEY_BYTES];
        memset(key_bytes, 'k', sizeof(key_bytes));
        const JparserKey large_key = {key_bytes, sizeof(key_bytes)};
        JparserPlan *replacement = plan;
        JparserBlock failed = live;
        const unsigned failures_before = backing_failures;
        fail_backing = 1;
        if (plan_failure) {
            CHECK(jparser_plan_create_in(pool, &large_key, 1, &replacement) == JP_NO_MEMORY);
            CHECK(replacement == NULL);
        } else {
            CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &failed) ==
                  JP_NO_MEMORY);
            CHECK(failed.owner == NULL && failed.generation == 0 && failed.capacity == 0);
            CHECK(failed.arena == 0 && failed.leaf == 0);
        }
        CHECK(fail_backing == 0 && backing_failures == failures_before + 1);
        const JparserAllocatorStats after = jparser_allocator_stats(pool);
        CHECK(after.reserved_bytes == 2 * JP_ALLOC_BASE_ARENA && after.arenas == 1);
        CHECK(after.reserved_system_bytes == before.reserved_system_bytes - cached_backing);
        CHECK(after.backing_allocations == before.backing_allocations);
        CHECK(after.backing_releases == before.backing_releases + 1);
        CHECK(after.live_blocks == before.live_blocks && after.live_bytes == before.live_bytes);
        CHECK(after.peak_live_bytes == before.peak_live_bytes);
        CHECK(jparser_allocator_data(pool, &live) == bytes);
        CHECK(memcmp(bytes, "{\"a\":1}", 7) == 0);
        for (size_t i = 7; i < live.capacity; ++i)
            CHECK(bytes[i] == ' ');
        JparserHit hit;
        JparserResult result = jparser_project(plan, bytes, live.capacity, &hit, 1);
        CHECK(result.status == JP_OK && result.match_count == 1);
        CHECK(hit.offset == 5 && hit.length == 1 && bytes[hit.offset] == '1');
        CHECK(jparser_allocator_destroy(pool) == JP_BUSY);
        if (plan_failure) {
            CHECK(jparser_plan_create_in(pool, &large_key, 1, &replacement) == JP_OK);
            CHECK(jparser_plan_bytes(replacement) == 2 * JP_ALLOC_BASE_ARENA);
            jparser_plan_destroy(replacement);
        } else {
            CHECK(jparser_allocator_acquire(pool, 2 * JP_ALLOC_BASE_ARENA, &failed) == JP_OK);
            CHECK(jparser_allocator_release(pool, &failed) == JP_OK);
        }
        CHECK(jparser_allocator_stats(pool).backing_allocations == before.backing_allocations + 1);
        CHECK(jparser_project(plan, bytes, live.capacity, &hit, 1).status == JP_OK);
        CHECK(jparser_allocator_release(pool, &live) == JP_OK);
        jparser_plan_destroy(plan);
        CHECK(jparser_allocator_stats(pool).live_blocks == 0);
        CHECK(jparser_allocator_destroy(pool) == JP_OK);
    }
}
#endif

int main(void) {
    split_merge_and_reuse();
    stale_lease_does_not_release_current_owner();
    adaptive_cache_and_live_storage();
    steady_batches_retain_fitting_cache();
    pool_plan_and_foreign_handles();
    trim_does_not_reclaim_a_larger_live_arena();
    randomized_lifetimes();
    allocation_limits_and_reclaimed_slots();
    same_capacity_recreated_arena_rejects_stale_lease();
    trim_selects_largest_eligible_arena();
    non_power_budget_clamp_and_regrowth();
#ifdef JP_TEST_ALLOC_FAILURE
    oom_after_idle_eviction();
#endif
    CHECK(jparser_allocator_destroy(NULL) == JP_OK);
    printf("{\"status\":\"passed\",\"checks\":%u,\"suite\":\"adaptive-buddy\"}\n", checks);
    return 0;
}
