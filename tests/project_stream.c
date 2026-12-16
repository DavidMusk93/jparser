#include "jparser.h"
#include "jparser_alloc.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Test-only transport: a little-endian uint32 length then exactly that many
 * bytes. Binary framing lets the independent oracle send invalid UTF-8/NUL. */
int main(int argc, char **argv) {
    if (argc - 1 > JP_MAX_KEYS)
        return 2;
    JparserKey keys[JP_MAX_KEYS];
    for (int i = 1; i < argc; ++i)
        keys[i - 1] = (JparserKey){(const unsigned char *)argv[i], strlen(argv[i])};
    JparserAllocator *pool = NULL;
    if (jparser_allocator_create(2 * JP_ALLOC_MAX_BLOCK, &pool) != JP_OK)
        return 2;
    JparserPlan *plan = NULL;
    if (jparser_plan_create_in(pool, keys, (size_t)(argc - 1), &plan) != JP_OK)
        return 2;
    JparserHit *hits = NULL;
    size_t capacity = 0;
    unsigned char header[4];
    size_t header_size;
    size_t rows = 0;
    while ((header_size = fread(header, 1, 4, stdin)) != 0) {
        if (header_size != 4)
            return 2;
        const uint32_t length = (uint32_t)header[0] | (uint32_t)header[1] << 8 |
                                (uint32_t)header[2] << 16 | (uint32_t)header[3] << 24;
        if (length > 16 * 1024 * 1024)
            return 2;
        JparserBlock input_block;
        if (jparser_allocator_acquire(pool, length == 0 ? 1 : length, &input_block) != JP_OK)
            return 2;
        unsigned char *input = jparser_allocator_data(pool, &input_block);
        if (input == NULL || fread(input, 1, length, stdin) != length)
            return 2;
        JparserResult result = jparser_project(plan, input, length, hits, capacity);
        if (result.status == JP_OUTPUT_FULL) {
            capacity = result.required_capacity;
            JparserHit *next = realloc(hits, capacity * sizeof(*hits));
            if (next == NULL)
                return 2;
            hits = next;
            result = jparser_project(plan, input, length, hits, capacity);
        }
        printf("{\"status\":%d,\"error_offset\":%zu,\"missing_mask\":%" PRIu64
               ",\"monotone\":%d,\"matches\":[",
               result.status, result.error_offset, result.missing_mask, result.monotone);
        for (size_t i = 0; i < result.match_count; ++i) {
            printf("%s[%" PRIu32 ",%d,%zu,%zu]", i == 0 ? "" : ",", hits[i].key_id, hits[i].kind,
                   hits[i].offset, hits[i].length);
        }
        puts("]}");
        if (fflush(stdout) == EOF)
            return 2;
        if (jparser_allocator_release(pool, &input_block) != JP_OK)
            return 2;
        if (++rows % 1024 == 0)
            jparser_allocator_trim(pool);
    }
    const int failed = ferror(stdin) || fflush(stdout) == EOF;
    free(hits);
    jparser_plan_destroy(plan);
    const JparserAllocatorStats stats = jparser_allocator_stats(pool);
    fprintf(stderr,
            "{\"allocator_rows\":%zu,\"backing_allocations\":%" PRIu64
            ",\"backing_releases\":%" PRIu64 ",\"reused_allocations\":%" PRIu64
            ",\"peak_live_bytes\":%zu,\"reserved_bytes\":%zu,\"live_blocks\":%zu}\n",
            rows, stats.backing_allocations, stats.backing_releases, stats.reused_allocations,
            stats.peak_live_bytes, stats.reserved_bytes, stats.live_blocks);
    const JparserStatus destroyed = jparser_allocator_destroy(pool);
    return failed || destroyed != JP_OK ? 2 : 0;
}
