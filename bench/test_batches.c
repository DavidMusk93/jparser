/* Exercise batch mechanics without weakening the CLI's 500 MiB admission gate. */
#define _POSIX_C_SOURCE 200809L
#include "simdjson_reference.h"
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static JparserResult observed_project(JpBenchSimdjson *reference, const char *input, size_t length,
                                      size_t available, JparserHit *hits, size_t capacity);
static void observed_reset(JpBenchSimdjson *reference);
static int observed_clock_gettime(clockid_t clock, struct timespec *time);

/* Intercept only this translation unit; production has no test hooks. */
#define jpbProjectReference observed_project
#define jpbResetReference observed_reset
#define clock_gettime observed_clock_gettime
#define main benchmark_entry_for_test
#include "bench_main.c"
#undef main
#undef clock_gettime
#undef jpbResetReference
#undef jpbProjectReference

#define CHECK(value)                                                                               \
    do {                                                                                           \
        if (!(value))                                                                              \
            fail(#value);                                                                          \
    } while (0)

static struct {
    JpBenchSimdjson *reference;
    unsigned clock_phase;
    size_t rows;
    size_t batch_rows;
    size_t batches;
    size_t resets;
} observation;

enum Mismatch { NO_MISMATCH, MATCH_COUNT, MISSING_MASK, MONOTONE, KEY_ID, KIND, OFFSET, LENGTH };
static enum Mismatch mismatch;
static size_t diagnostic_row;

static int observed_clock_gettime(clockid_t clock, struct timespec *time) {
    if (observation.reference != NULL) {
        static const clockid_t clocks[] = {CLOCK_MONOTONIC, CLOCK_PROCESS_CPUTIME_ID,
                                           CLOCK_PROCESS_CPUTIME_ID, CLOCK_MONOTONIC};
        CHECK(clock == clocks[observation.clock_phase]);
        if (observation.clock_phase == 0) {
            ++observation.batches;
            observation.batch_rows = 0;
        } else if (observation.clock_phase == 2) {
            CHECK(observation.batch_rows != 0);
            CHECK(observation.resets == observation.batches);
            CHECK(jpbReferenceCapacity(observation.reference) == 0);
        }
        observation.clock_phase = (observation.clock_phase + 1) % 4;
    }
    return clock_gettime(clock, time);
}

static JparserResult observed_project(JpBenchSimdjson *reference, const char *input, size_t length,
                                      size_t available, JparserHit *hits, size_t capacity) {
    if (observation.reference != NULL) {
        CHECK(reference == observation.reference && observation.clock_phase == 2);
        if (observation.batch_rows == 0)
            CHECK(jpbReferenceCapacity(reference) == 0);
        ++observation.rows;
        ++observation.batch_rows;
    }
    JparserResult result = jpbProjectReference(reference, input, length, available, hits, capacity);
    if (mismatch != NO_MISMATCH && ++diagnostic_row == 2) {
        CHECK(result.status == JP_OK && result.match_count == 2);
        switch (mismatch) {
        case MATCH_COUNT:
            ++result.match_count;
            break;
        case MISSING_MASK:
            result.missing_mask = 2;
            break;
        case MONOTONE:
            result.monotone = 0;
            break;
        case KEY_ID:
            hits[1].key_id = 2;
            break;
        case KIND:
            hits[1].kind = JP_NULL;
            break;
        case OFFSET:
            ++hits[1].offset;
            break;
        case LENGTH:
            ++hits[1].length;
            break;
        case NO_MISMATCH:
            break;
        }
    }
    return result;
}

static void observed_reset(JpBenchSimdjson *reference) {
    if (observation.reference != NULL) {
        CHECK(reference == observation.reference && observation.clock_phase == 2);
        CHECK(observation.batch_rows != 0);
        CHECK(observation.resets + 1 == observation.batches);
        CHECK(jpbReferenceCapacity(reference) != 0);
        ++observation.resets;
    }
    jpbResetReference(reference);
    CHECK(jpbReferenceCapacity(reference) == 0);
}

static void check_batches(const BenchInput *input, size_t batches, size_t max_rows,
                          size_t max_bytes) {
    const JparserKey keys[] = {{(const unsigned char *)"a", 1}, {(const unsigned char *)"b", 1}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create(keys, 2, &plan) == JP_OK);
    JpBenchSimdjson *reference = jpbCreateReference(keys, 2);
    CHECK(reference != NULL);
    JparserHit actual[HIT_CAPACITY], expected[HIT_CAPACITY];
    JparserHit jparser_hits[HIT_CAPACITY], reference_hits[HIT_CAPACITY];
    const uint64_t verified = verify(input, plan, reference, actual, expected);
    jpbResetReference(reference);
    const BenchRun a = measure(input, plan, NULL, jparser_hits);
    CHECK(a.hash == verified);
    memset(&observation, 0, sizeof(observation));
    observation.reference = reference;
    const BenchRun b = measure(input, NULL, reference, reference_hits);
    CHECK(b.hash == verified);
    CHECK(observation.rows == input->count && observation.batches == batches);
    CHECK(observation.resets == batches && observation.clock_phase == 0);
    observation.reference = NULL;
    CHECK(a.batches == batches && b.batches == batches);
    CHECK(a.max_batch_rows == max_rows && b.max_batch_rows == max_rows);
    CHECK(a.max_batch_bytes == max_bytes && b.max_batch_bytes == max_bytes);
    CHECK(jpbReferenceCapacity(reference) == 0);
    jpbDestroyReference(reference);
    jparser_plan_destroy(plan);
}

static void row_limit(void) {
    enum { ROWS = 2 * BATCH_ROWS + 2, STRIDE = 32 };
    const char *records[] = {"{\"a\":1}", "{\"a\":null}", "{\"b\":2}", "{\"a\":[1,2]}",
                             "{\"b\":false,\"a\":\"x\"}"};
    BenchInput input = {0};
    input.count = ROWS;
    input.bytes = calloc(1, ROWS * STRIDE + 64);
    input.rows = calloc(ROWS, sizeof(BenchRow));
    CHECK(input.bytes != NULL && input.rows != NULL);
    size_t batch_bytes = 0, max_bytes = 0;
    for (size_t i = 0; i < ROWS; ++i) {
        const char *record = records[i % (sizeof(records) / sizeof(records[0]))];
        const size_t length = strlen(record);
        CHECK(length + 1 <= STRIDE);
        memcpy(input.bytes + input.size, record, length);
        input.rows[i] = (BenchRow){input.size, length};
        input.size += length;
        input.bytes[input.size++] = '\n';
        batch_bytes += length;
        if (batch_bytes > max_bytes)
            max_bytes = batch_bytes;
        if ((i + 1) % BATCH_ROWS == 0)
            batch_bytes = 0;
    }
    check_batches(&input, 3, BATCH_ROWS, max_bytes);
    free(input.rows);
    free(input.bytes);
}

static void byte_limit(size_t large, size_t expected_batches, size_t expected_max) {
    BenchInput input = {0};
    input.count = 2;
    input.size = large + 1 + 7;
    input.bytes = calloc(1, input.size + 64);
    CHECK(input.bytes != NULL);
    memcpy(input.bytes, "{\"a\":\"", 6);
    memset(input.bytes + 6, 'x', large - 8);
    memcpy(input.bytes + large - 2, "\"}\n{\"a\":1}", 10);
    BenchRow rows[] = {{0, large}, {large + 1, 7}};
    input.rows = rows;
    check_batches(&input, expected_batches, expected_batches == 1 ? 2 : 1, expected_max);
    free(input.bytes);
}

static int check_mismatch(enum Mismatch injected, const char *expected) {
    int output[2], errors[2];
    CHECK(pipe(output) == 0 && pipe(errors) == 0);
    const pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        CHECK(dup2(output[1], STDOUT_FILENO) >= 0);
        CHECK(dup2(errors[1], STDERR_FILENO) >= 0);
        close(output[0]);
        close(output[1]);
        close(errors[0]);
        close(errors[1]);
        char text[128] = "{\"a\":0}\n{\"a\":0,\"private-query-key\":\"private-payload\"}";
        BenchRow rows[] = {{0, 7}, {8, strlen(text) - 8}};
        BenchInput input = {.bytes = text, .size = strlen(text), .rows = rows, .count = 2};
        const JparserKey keys[] = {{(const unsigned char *)"a", 1},
                                   {(const unsigned char *)"private-query-key", 17}};
        JparserPlan *plan = NULL;
        CHECK(jparser_plan_create(keys, 2, &plan) == JP_OK);
        JpBenchSimdjson *reference = jpbCreateReference(keys, 2);
        CHECK(reference != NULL);
        JparserHit actual[HIT_CAPACITY], reference_hits[HIT_CAPACITY];
        mismatch = injected;
        diagnostic_row = 0;
        (void)verify(&input, plan, reference, actual, reference_hits);
        _exit(0);
    }
    close(output[1]);
    close(errors[1]);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    char diagnostic[1024], stdout_byte;
    const ssize_t length = read(errors[0], diagnostic, sizeof(diagnostic) - 1);
    CHECK(length >= 0);
    diagnostic[length] = '\0';
    CHECK(read(output[0], &stdout_byte, 1) == 0);
    close(output[0]);
    close(errors[0]);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 2);
    CHECK(strstr(diagnostic, "private-query-key") == NULL);
    CHECK(strstr(diagnostic, "private-payload") == NULL);
    if (strcmp(diagnostic, expected) != 0) {
        fprintf(stderr, "mismatch case %d: expected %sreceived %s", injected, expected, diagnostic);
        return 0;
    }
    return 1;
}

static void mismatch_diagnostics(void) {
    const char *metadata[] = {
        "match_count=3 missing_mask=0x0000000000000000 monotone=1",
        "match_count=2 missing_mask=0x0000000000000002 monotone=1",
        "match_count=2 missing_mask=0x0000000000000000 monotone=0",
    };
    const char *spans[] = {
        "key_id=2 kind=1 offset=27 length=17",
        "key_id=1 kind=7 offset=27 length=17",
        "key_id=1 kind=1 offset=28 length=17",
        "key_id=1 kind=1 offset=27 length=18",
    };
    int passed = 1;
    for (enum Mismatch fault = MATCH_COUNT; fault <= LENGTH; ++fault) {
        char expected[512];
        if (fault <= MONOTONE)
            snprintf(expected, sizeof(expected),
                     "jparser benchmark: row 2 (byte offset 8): reference result metadata "
                     "mismatch: actual(match_count=2 missing_mask=0x0000000000000000 monotone=1) "
                     "reference(%s)\n",
                     metadata[fault - MATCH_COUNT]);
        else
            snprintf(expected, sizeof(expected),
                     "jparser benchmark: row 2 (byte offset 8): reference exact-span mismatch "
                     "at hit[1]: actual(key_id=1 kind=1 offset=27 length=17) reference(%s)\n",
                     spans[fault - KEY_ID]);
        passed &= check_mismatch(fault, expected);
    }
    CHECK(passed);
}

int main(void) {
    row_limit();
    byte_limit(BATCH_BYTES - 7, 1, BATCH_BYTES);
    byte_limit(BATCH_BYTES - 6, 2, BATCH_BYTES - 6);
    byte_limit(BATCH_BYTES + 1, 2, BATCH_BYTES + 1);
    mismatch_diagnostics();
    puts("{\"status\":\"passed\",\"batch_cases\":4,\"diagnostic_cases\":7,"
         "\"reference_capacity_after_batch\":0}");
    return 0;
}
