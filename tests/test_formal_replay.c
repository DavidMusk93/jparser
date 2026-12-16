#include "jparser_alloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* Projection TLC trace: <<a,b>>, capacity zero, invalid trailing input.
 * An early-return mutation reports OUTPUT_FULL instead of INVALID_JSON. */
static void projection_trace(void) {
    const JparserKey keys[] = {{(const unsigned char *)"a", 1}, {(const unsigned char *)"b", 1}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create(keys, 2, &plan) == JP_OK);
    const char *input = "{\"a\":1,\"b\":2} false";
    const JparserResult result = jparser_project(plan, input, strlen(input), NULL, 0);
    printf("{\"trace\":\"projection\",\"status\":%d,\"required_capacity\":%zu}\n", result.status,
           result.required_capacity);
    CHECK(result.status == JP_INVALID_JSON);
    CHECK(result.match_count == 0 && result.required_capacity == 0);
    jparser_plan_destroy(plan);
}

static JparserAllocator *replay_pool(void) {
    JparserAllocator *pool = NULL;
    CHECK(jparser_allocator_create(12 * 16384, &pool) == JP_OK);
    return pool;
}

/* Buddy TLC trace: allocate unit 0, release token 1, reuse unit 0 with
 * token 2, then retry the stale token 1 release. One model unit is 16 KiB. */
static void stale_trace(void) {
    JparserAllocator *pool = replay_pool();
    JparserBlock block;
    CHECK(jparser_allocator_acquire(pool, 16384, &block) == JP_OK);
    const JparserBlock first = block;
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 16384, &block) == JP_OK);
    CHECK(block.arena == first.arena && block.leaf == first.leaf);
    JparserBlock stale = first;
    const JparserStatus status = jparser_allocator_release(pool, &stale);
    printf("{\"trace\":\"stale\",\"status\":%d,\"live_blocks\":%zu}\n", status,
           jparser_allocator_stats(pool).live_blocks);
    CHECK(status == JP_ARGUMENT);
    CHECK(jparser_allocator_stats(pool).live_blocks == 1);
    CHECK(jparser_allocator_release(pool, &block) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

/* Buddy TLC trace: 1-unit and 4-unit live leases pin 4/8-unit arenas.
 * Peak=5 sets target=8. With the live guard removed, only the smaller
 * arena is eligible: removing it leaves 8 units. Both must stay live. */
static void trim_trace(void) {
    JparserAllocator *pool = replay_pool();
    JparserBlock first, second;
    CHECK(jparser_allocator_acquire(pool, 16384, &first) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 4 * 16384, &second) == JP_OK);
    memset(jparser_allocator_data(pool, &first), 0x31, first.capacity);
    memset(jparser_allocator_data(pool, &second), 0x42, second.capacity);
    const size_t released = jparser_allocator_trim(pool);
    const int first_valid = jparser_allocator_data(pool, &first) != NULL;
    const int second_valid = jparser_allocator_data(pool, &second) != NULL;
    printf("{\"trace\":\"trim\",\"released\":%zu,\"first_valid\":%d,\"second_valid\":%d}\n",
           released, first_valid, second_valid);
    CHECK(released == 0 && first_valid && second_valid);
    CHECK(jparser_allocator_stats(pool).cache_target_bytes == 8 * 16384);
    CHECK(jparser_allocator_stats(pool).live_blocks == 2);
    CHECK(((unsigned char *)jparser_allocator_data(pool, &first))[100] == 0x31);
    CHECK(((unsigned char *)jparser_allocator_data(pool, &second))[100] == 0x42);
    CHECK(jparser_allocator_release(pool, &first) == JP_OK);
    CHECK(jparser_allocator_release(pool, &second) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

/* Buddy cache-mutation TLC trace: allocate 1/4 units, release the 4-unit
 * lease, trim to target=8. The idle 8-unit arena fits the target, and
 * removing it would leave only 4 units, so it is retained as cache slack. */
static void cache_trace(void) {
    JparserAllocator *pool = replay_pool();
    JparserBlock held, input;
    CHECK(jparser_allocator_acquire(pool, 16384, &held) == JP_OK);
    CHECK(jparser_allocator_acquire(pool, 4 * 16384, &input) == JP_OK);
    memset(jparser_allocator_data(pool, &held), 0x52, held.capacity);
    CHECK(jparser_allocator_release(pool, &input) == JP_OK);
    const size_t released = jparser_allocator_trim(pool);
    const JparserAllocatorStats stats = jparser_allocator_stats(pool);
    printf("{\"trace\":\"cache\",\"released\":%zu,\"reserved\":%zu,\"target\":%zu}\n", released,
           stats.reserved_bytes, stats.cache_target_bytes);
    CHECK(released == 0 && stats.reserved_bytes == 12 * 16384);
    CHECK(stats.cache_target_bytes == 8 * 16384 && stats.live_blocks == 1);
    CHECK(((unsigned char *)jparser_allocator_data(pool, &held))[100] == 0x52);
    CHECK(jparser_allocator_release(pool, &held) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

/* Additional C regression, not a TLC counterexample: generation identity
 * must survive destruction and recreation of the same arena slot. */
static void recreate_trace(void) {
    JparserAllocator *pool = replay_pool();
    JparserBlock first, replacement;
    CHECK(jparser_allocator_acquire(pool, 8 * 16384, &first) == JP_OK);
    JparserBlock stale = first;
    CHECK(jparser_allocator_release(pool, &first) == JP_OK);
    jparser_allocator_trim(pool);
    CHECK(jparser_allocator_trim(pool) > 0);
    CHECK(jparser_allocator_stats(pool).reserved_bytes == 0);
    CHECK(jparser_allocator_acquire(pool, 8 * 16384, &replacement) == JP_OK);
    CHECK(stale.owner == replacement.owner && stale.arena == replacement.arena);
    CHECK(stale.leaf == replacement.leaf && stale.capacity == replacement.capacity);
    memset(jparser_allocator_data(pool, &replacement), 0x6d, replacement.capacity);
    const int stale_valid = jparser_allocator_data(pool, &stale) != NULL;
    const JparserStatus status = jparser_allocator_release(pool, &stale);
    printf("{\"trace\":\"recreate\",\"status\":%d,\"stale_valid\":%d,\"live_blocks\":%zu}\n",
           status, stale_valid, jparser_allocator_stats(pool).live_blocks);
    CHECK(first.generation == 0 && replacement.generation != 0);
    CHECK(stale.generation != replacement.generation);
    CHECK(!stale_valid && status == JP_ARGUMENT);
    CHECK(jparser_allocator_stats(pool).live_blocks == 1);
    CHECK(jparser_allocator_stats(pool).live_bytes == replacement.capacity);
    const unsigned char *bytes = jparser_allocator_data(pool, &replacement);
    CHECK(bytes != NULL);
    for (size_t i = 0; i < replacement.capacity; ++i)
        CHECK(bytes[i] == 0x6d);
    CHECK(jparser_allocator_release(pool, &replacement) == JP_OK);
    CHECK(jparser_allocator_destroy(pool) == JP_OK);
}

int main(int argc, char **argv) {
    if (argc == 1) {
        projection_trace();
        stale_trace();
        trim_trace();
        cache_trace();
        recreate_trace();
    } else if (strcmp(argv[1], "projection") == 0) {
        projection_trace();
    } else if (strcmp(argv[1], "stale") == 0) {
        stale_trace();
    } else if (strcmp(argv[1], "trim") == 0) {
        trim_trace();
    } else if (strcmp(argv[1], "cache") == 0) {
        cache_trace();
    } else if (strcmp(argv[1], "recreate") == 0) {
        recreate_trace();
    } else {
        return 2;
    }
    return 0;
}
