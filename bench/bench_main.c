#define _POSIX_C_SOURCE 200809L
#include "jparser_alloc.h"
#include "simdjson_reference.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    HIT_CAPACITY = 4096,
    BATCH_ROWS = 1024,
    BATCH_BYTES = 16 * 1024 * 1024,
    POOL_LIMIT = 32 * 1024 * 1024
};
#define INPUT_OWNER_BUDGET (UINT64_C(8) * 1024 * 1024 * 1024)

typedef struct BenchRow {
    size_t offset;
    size_t length;
} BenchRow;

typedef struct BenchInput {
    char *bytes;
    size_t size;
    size_t payload_bytes;
    BenchRow *rows;
    size_t count;
    size_t max_record;
} BenchInput;

static void fail(const char *message) {
    fprintf(stderr, "jparser benchmark: %s\n", message);
    exit(2);
}

static void *allocate(size_t size) {
    void *memory = malloc(size == 0 ? 1 : size);
    if (memory == NULL)
        fail("allocation failed");
    return memory;
}

static BenchInput load_input(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0)
        fail("cannot open/seek input");
    const long file_size = ftell(file);
    if (file_size < 0 || (uint64_t)file_size > INPUT_OWNER_BUDGET - 64)
        fail("input must be a seekable file no larger than 8 GiB");
    rewind(file);
    BenchInput input = {0};
    input.size = (size_t)file_size;
    input.bytes = allocate(input.size + 64);
    if (fread(input.bytes, 1, input.size, file) != input.size || fclose(file) != 0)
        fail("input read failed");
    memset(input.bytes + input.size, 0, 64);
    for (size_t start = 0; start < input.size;) {
        const char *end = memchr(input.bytes + start, '\n', input.size - start);
        ++input.count;
        start = end == NULL ? input.size : (size_t)(end - input.bytes) + 1;
    }
    if (input.count > (UINT64_C(4) * 1024 * 1024 * 1024) / sizeof(BenchRow))
        fail("row index exceeds 4 GiB bound");
    input.rows = allocate(input.count * sizeof(BenchRow));
    size_t row = 0;
    for (size_t start = 0; start < input.size;) {
        const char *end = memchr(input.bytes + start, '\n', input.size - start);
        const size_t stop = end == NULL ? input.size : (size_t)(end - input.bytes);
        input.rows[row++] = (BenchRow){start, stop - start};
        input.payload_bytes += stop - start;
        if (stop - start > input.max_record)
            input.max_record = stop - start;
        start = stop + 1;
    }
    if (input.payload_bytes < 500 * 1024 * 1024)
        fail("at least 500 MiB of actual payload is required");
    return input;
}

static uint64_t clock_ns(clockid_t clock) {
    struct timespec time;
    if (clock_gettime(clock, &time) != 0)
        fail("clock_gettime failed");
    return (uint64_t)time.tv_sec * UINT64_C(1000000000) + (uint64_t)time.tv_nsec;
}

static uint64_t mix(uint64_t hash, uint64_t value) {
    return (hash ^ value) * UINT64_C(1099511628211);
}

/* A non-cryptographic execution checksum, not an input identity oracle.
 * The separate verify command compares every selected span field-for-field. */
static uint64_t consume(uint64_t hash, JparserResult result, const JparserHit *hits) {
    hash = mix(hash, result.match_count);
    hash = mix(hash, result.missing_mask);
    hash = mix(hash, (uint64_t)result.monotone);
    for (size_t i = 0; i < result.match_count; ++i) {
        hash = mix(hash, hits[i].key_id);
        hash = mix(hash, (uint64_t)hits[i].kind);
        hash = mix(hash, hits[i].offset);
        hash = mix(hash, hits[i].length);
    }
    return hash;
}

static void check_status(JparserResult result, size_t row) {
    if (result.status != JP_OK) {
        fprintf(stderr, "jparser benchmark: row %zu: %s\n", row + 1,
                jparser_status_string(result.status));
        exit(1);
    }
}

static uint64_t verify(const BenchInput *input, JparserPlan *plan, JpBenchSimdjson *reference,
                       JparserHit *actual, JparserHit *expected) {
    uint64_t hash = UINT64_C(1469598103934665603);
    for (size_t i = 0; i < input->count; ++i) {
        const BenchRow row = input->rows[i];
        const char *text = input->bytes + row.offset;
        JparserResult a = jparser_project(plan, text, row.length, actual, HIT_CAPACITY);
        JparserResult b = jpbProjectReference(
            reference, text, row.length, input->size + 64 - row.offset, expected, HIT_CAPACITY);
        check_status(a, i);
        check_status(b, i);
        if (a.match_count != b.match_count || a.missing_mask != b.missing_mask ||
            a.monotone != b.monotone) {
            fprintf(stderr,
                    "jparser benchmark: row %zu (byte offset %zu): reference result metadata "
                    "mismatch: actual(match_count=%zu missing_mask=0x%016" PRIx64
                    " monotone=%d) reference(match_count=%zu missing_mask=0x%016" PRIx64
                    " monotone=%d)\n",
                    i + 1, row.offset, a.match_count, a.missing_mask, a.monotone, b.match_count,
                    b.missing_mask, b.monotone);
            exit(2);
        }
        for (size_t hit = 0; hit < a.match_count; ++hit) {
            if (actual[hit].key_id != expected[hit].key_id ||
                actual[hit].kind != expected[hit].kind ||
                actual[hit].offset != expected[hit].offset ||
                actual[hit].length != expected[hit].length) {
                fprintf(stderr,
                        "jparser benchmark: row %zu (byte offset %zu): reference exact-span "
                        "mismatch at hit[%zu]: actual(key_id=%" PRIu32
                        " kind=%d offset=%zu length=%zu) reference(key_id=%" PRIu32
                        " kind=%d offset=%zu length=%zu)\n",
                        i + 1, row.offset, hit, actual[hit].key_id, (int)actual[hit].kind,
                        actual[hit].offset, actual[hit].length, expected[hit].key_id,
                        (int)expected[hit].kind, expected[hit].offset, expected[hit].length);
                exit(2);
            }
        }
        hash = consume(hash, b, expected);
    }
    return hash;
}

typedef struct BenchRun {
    uint64_t hash;
    uint64_t decode_cpu_ns;
    uint64_t decode_wall_ns;
    size_t batches;
    size_t max_batch_rows;
    size_t max_batch_bytes;
} BenchRun;

/* Both arms borrow the same retained input. Payload-byte accounting excludes
 * JSONL separators and permits one oversized record in an otherwise empty batch. */
static BenchRun measure(const BenchInput *input, JparserPlan *plan, JpBenchSimdjson *reference,
                        JparserHit *hits) {
    BenchRun run = {.hash = UINT64_C(1469598103934665603)};
    for (size_t begin = 0; begin < input->count;) {
        size_t end = begin;
        size_t bytes = 0;
        while (end < input->count && end - begin < BATCH_ROWS) {
            const size_t next = bytes + input->rows[end].length;
            if (next > BATCH_BYTES && end != begin)
                break;
            bytes = next;
            ++end;
        }
        if (end == begin)
            fail("batch cannot hold a complete record");
        ++run.batches;
        if (end - begin > run.max_batch_rows)
            run.max_batch_rows = end - begin;
        if (bytes > run.max_batch_bytes)
            run.max_batch_bytes = bytes;
        const uint64_t wall_start = clock_ns(CLOCK_MONOTONIC);
        const uint64_t cpu_start = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
        for (size_t i = begin; i < end; ++i) {
            const BenchRow row = input->rows[i];
            JparserResult result =
                reference != NULL
                    ? jpbProjectReference(reference, input->bytes + row.offset, row.length,
                                          input->size + 64 - row.offset, hits, HIT_CAPACITY)
                    : jparser_project(plan, input->bytes + row.offset, row.length, hits,
                                      HIT_CAPACITY);
            check_status(result, i);
            run.hash = consume(run.hash, result, hits);
        }
        if (reference != NULL)
            jpbResetReference(reference);
        run.decode_cpu_ns += clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu_start;
        run.decode_wall_ns += clock_ns(CLOCK_MONOTONIC) - wall_start;
        begin = end;
    }
    return run;
}

static int is_hex(const char *text, size_t length) {
    if (strlen(text) != length)
        return 0;
    for (size_t i = 0; i < length; ++i)
        if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f')))
            return 0;
    return 1;
}

int main(int argc, char **argv) {
    static const char usage[] =
        "usage: contract | verify INPUT KEY... | measure jparser|simdjson INPUT ORACLE_SHA "
        "SIGNATURE KEY... | --help";
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts(usage);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "contract") == 0) {
        printf("{\"batch_rows\":%d,\"batch_bytes\":%d,\"scratch_pool_limit_bytes\":%d,"
               "\"input_owner_budget_bytes\":%" PRIu64 ",\"batch_payload_copy\":false,"
               "\"reference_parser_lifetime\":\"batch\","
               "\"hit_capacity\":%d,\"warmup_passes\":1,\"measured_passes\":1}\n",
               BATCH_ROWS, BATCH_BYTES, POOL_LIMIT, INPUT_OWNER_BUDGET, HIT_CAPACITY);
        return 0;
    }
    const int verify_only = argc >= 4 && strcmp(argv[1], "verify") == 0;
    const int timed = argc >= 7 && strcmp(argv[1], "measure") == 0;
    if (!verify_only && !timed)
        fail(usage);
    const int key_start = verify_only ? 3 : 6;
    const size_t key_count = (size_t)(argc - key_start);
    if (key_count > JP_MAX_KEYS)
        fail("at most 64 query keys");
    int use_reference = 0;
    uint64_t expected_hash = 0;
    if (timed) {
        use_reference = strcmp(argv[2], "simdjson") == 0;
        if (!use_reference && strcmp(argv[2], "jparser") != 0)
            fail("unknown backend");
        if (!is_hex(argv[4], 64) || !is_hex(argv[5], 16))
            fail("oracle SHA and execution signature must be lowercase hex");
        expected_hash = strtoull(argv[5], NULL, 16);
    }
    JparserKey keys[JP_MAX_KEYS];
    for (size_t i = 0; i < key_count; ++i) {
        const char *key = argv[key_start + (int)i];
        keys[i] = (JparserKey){(const unsigned char *)key, strlen(key)};
    }
    /* Check query arguments before opening the data, identically for both arms. */
    JparserPlan *checked_plan = NULL;
    if (jparser_plan_create(keys, key_count, &checked_plan) != JP_OK)
        fail("invalid key plan");
    jparser_plan_destroy(checked_plan);
    BenchInput input = load_input(argv[verify_only ? 2 : 3]);
    JparserAllocator *pool = NULL;
    JparserBlock hit_block;
    if (jparser_allocator_create(POOL_LIMIT, &pool) != JP_OK ||
        jparser_allocator_acquire(pool, HIT_CAPACITY * sizeof(JparserHit), &hit_block) != JP_OK)
        fail("cannot allocate shared batch buffers");
    JparserHit *actual = jparser_allocator_data(pool, &hit_block);
    JparserPlan *plan = NULL;
    if ((!use_reference || verify_only) &&
        jparser_plan_create_in(pool, keys, key_count, &plan) != JP_OK)
        fail("cannot allocate query plan");
    JpBenchSimdjson *reference = NULL;
    if (use_reference || verify_only) {
        reference = jpbCreateReference(keys, key_count);
        if (reference == NULL)
            fail("cannot allocate simdjson reference");
    }
    JparserHit *expected = verify_only ? allocate(HIT_CAPACITY * sizeof(JparserHit)) : NULL;
    if (verify_only) {
        const uint64_t verified = verify(&input, plan, reference, actual, expected);
        jpbResetReference(reference);
        const BenchRun a = measure(&input, plan, NULL, actual);
        const BenchRun b = measure(&input, NULL, reference, actual);
        if (a.hash != verified || b.hash != verified || a.batches != b.batches)
            fail("batched execution differs from exact-span oracle");
        printf("{\"status\":\"passed\",\"rows\":%zu,\"payload_bytes\":%zu,"
               "\"signature\":\"%016" PRIx64 "\",\"keys\":%zu,\"batches\":%zu,"
               "\"batch_rows\":%d,\"batch_bytes\":%d,\"pool_limit_bytes\":%d}\n",
               input.count, input.payload_bytes, verified, key_count, a.batches, BATCH_ROWS,
               BATCH_BYTES, POOL_LIMIT);
    } else {
        const BenchRun warmup = measure(&input, plan, reference, actual);
        if (warmup.hash != expected_hash)
            fail("warmup execution signature differs from frozen oracle");
        const JparserAllocatorStats before = jparser_allocator_stats(pool);
        const uint64_t wall_start = clock_ns(CLOCK_MONOTONIC);
        const uint64_t cpu_start = clock_ns(CLOCK_PROCESS_CPUTIME_ID);
        const BenchRun measured = measure(&input, plan, reference, actual);
        const uint64_t cpu_ns = clock_ns(CLOCK_PROCESS_CPUTIME_ID) - cpu_start;
        const uint64_t wall_end = clock_ns(CLOCK_MONOTONIC);
        const uint64_t wall_ns = wall_end - wall_start;
        const JparserAllocatorStats after = jparser_allocator_stats(pool);
        if (measured.hash != expected_hash || measured.batches != warmup.batches)
            fail("measured execution signature differs from frozen oracle");
        if (after.backing_allocations != before.backing_allocations)
            fail("shared pool grew inside measured window");
        printf(
            "{\"schema_version\":1,\"operations\":%zu,\"errors\":0,"
            "\"result_digest\":\"%s\",\"latency_ms\":null,\"allocations\":null,"
            "\"wire_bytes\":null,\"debug_task_ms\":%.9f,\"metadata\":{"
            "\"rows\":%zu,\"payload_bytes\":%zu,\"keys\":%zu,"
            "\"native_wall_ns\":%" PRIu64 ",\"native_cpu_ns\":%" PRIu64 ","
            "\"native_start_monotonic_ns\":%" PRIu64 ",\"native_end_monotonic_ns\":%" PRIu64 ","
            "\"signature\":\"%016" PRIx64 "\",\"backend\":\"%s\","
            "\"simdjson_implementation\":\"%s\","
            "\"decode_cpu_ns\":%" PRIu64 ",\"decode_wall_ns\":%" PRIu64 ","
            "\"batches\":%zu,\"batch_rows\":%d,\"batch_bytes\":%d,"
            "\"max_batch_rows\":%zu,\"max_batch_bytes\":%zu,\"max_record_bytes\":%zu,"
            "\"scratch_pool_limit_bytes\":%d,\"pool_reserved_bytes\":%zu,"
            "\"pool_reserved_system_bytes\":%zu,\"pool_backing_allocations_timed\":0,"
            "\"input_owner_budget_bytes\":%" PRIu64 ",\"batch_payload_copy\":false,"
            "\"reference_parser_lifetime\":\"batch\","
            "\"hit_capacity\":%d,\"warmup_passes\":1,\"measured_passes\":1,"
            "\"native_scope\":\"batch scheduling + complete validation + projection + checksum\","
            "\"decode_scope\":\"complete validation + projection + checksum + batch parser "
            "lifecycle\","
            "\"resource_scope\":\"whole process including input and selected-arm warmup\"}}\n",
            input.count, argv[4], (double)measured.decode_wall_ns / 1e6, input.count,
            input.payload_bytes, key_count, wall_ns, cpu_ns, wall_start, wall_end, measured.hash,
            use_reference ? "simdjson-validated-spans" : jparser_scan_backend(),
            use_reference ? jpbReferenceBackend() : "not-created", measured.decode_cpu_ns,
            measured.decode_wall_ns, measured.batches, BATCH_ROWS, BATCH_BYTES,
            measured.max_batch_rows, measured.max_batch_bytes, input.max_record, POOL_LIMIT,
            after.reserved_bytes, after.reserved_system_bytes, INPUT_OWNER_BUDGET, HIT_CAPACITY);
    }
    free(expected);
    free(input.rows);
    free(input.bytes);
    jpbDestroyReference(reference);
    jparser_plan_destroy(plan);
    if (jparser_allocator_release(pool, &hit_block) != JP_OK ||
        jparser_allocator_destroy(pool) != JP_OK)
        fail("batch pool still owns live storage");
    return 0;
}
