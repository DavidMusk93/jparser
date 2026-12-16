#define _GNU_SOURCE
#include "jparser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static unsigned checks;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static JparserPlan *make_plan(void) {
    const JparserKey keys[] = {{(const unsigned char *)"a", 1},
                               {(const unsigned char *)"b", 1},
                               {(const unsigned char *)"c", 1},
                               {(const unsigned char *)"d", 1},
                               {(const unsigned char *)"e", 1}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create(keys, 5, &plan) == JP_OK);
    CHECK(plan != NULL && jparser_plan_bytes(plan) > 0);
    return plan;
}

static void check_hit(const char *input, const JparserHit *hit, unsigned id, JparserKind kind,
                      const char *expected) {
    const size_t size = strlen(input);
    CHECK(hit->key_id == id && hit->kind == kind);
    CHECK(hit->offset <= size && hit->length <= size - hit->offset);
    CHECK(hit->length == strlen(expected));
    CHECK(memcmp(input + hit->offset, expected, hit->length) == 0);
}

static void projection_and_order(JparserPlan *plan) {
    JparserHit hits[16];
    const char *input = "{\"b\":1,\"e\":null}";
    JparserResult result = jparser_project(plan, input, strlen(input), hits, 16);
    CHECK(result.status == JP_OK && result.match_count == 2);
    CHECK(result.monotone && result.missing_mask == ((1u << 0) | (1u << 2) | (1u << 3)));
    check_hit(input, &hits[0], 1, JP_NUMBER, "1");
    check_hit(input, &hits[1], 4, JP_NULL, "null");
    input = "{\"b\":1,\"e\":2,\"c\":3}";
    result = jparser_project(plan, input, strlen(input), hits, 16);
    CHECK(result.status == JP_OK && result.match_count == 3 && !result.monotone);
    CHECK(result.missing_mask == ((1u << 0) | (1u << 3)));
    check_hit(input, &hits[2], 2, JP_NUMBER, "3");
    input = "{\"a\":null,\"a\":2,\"a\":\"\",\"x\":{\"a\":9}}";
    result = jparser_project(plan, input, strlen(input), hits, 16);
    CHECK(result.status == JP_OK && result.match_count == 3);
    check_hit(input, &hits[0], 0, JP_NULL, "null");
    check_hit(input, &hits[1], 0, JP_NUMBER, "2");
    check_hit(input, &hits[2], 0, JP_STRING, "\"\"");
    input = "{\"x\":{\"a\":2},\"s\":\"\\\"a\\\":5\",\"a\": [1,{\"b\":3}]}";
    result = jparser_project(plan, input, strlen(input), hits, 16);
    CHECK(result.status == JP_OK && result.match_count == 1);
    check_hit(input, &hits[0], 0, JP_ARRAY, "[1,{\"b\":3}]");
    input = "{\"\\u0061\":-0.25E+3,\"prefix_a\":0,\"abc\":4}";
    result = jparser_project(plan, input, strlen(input), hits, 16);
    CHECK(result.status == JP_OK && result.match_count == 1);
    check_hit(input, &hits[0], 0, JP_NUMBER, "-0.25E+3");
}

static void unicode_queries(void) {
    unsigned char name[] = {'x', 0, 'y'};
    const JparserKey keys[] = {{name, sizeof(name)},
                               {(const unsigned char *)"\xf0\x9d\x84\x9e", 4},
                               {(const unsigned char *)"", 0}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create(keys, 3, &plan) == JP_OK);
    name[0] = 'q';
    const char *input = "{\"x\\u0000y\":true,\"\\uD834\\uDD1E\":false,\"\":\"a\\\\b\"}";
    JparserHit hits[3];
    JparserResult result = jparser_project(plan, input, strlen(input), hits, 3);
    CHECK(result.status == JP_OK && result.match_count == 3 && result.missing_mask == 0);
    check_hit(input, &hits[0], 0, JP_TRUE, "true");
    check_hit(input, &hits[1], 1, JP_FALSE, "false");
    check_hit(input, &hits[2], 2, JP_STRING, "\"a\\\\b\"");
    jparser_plan_destroy(plan);
}

static void invalid_documents(JparserPlan *plan) {
    const char *inputs[] = {"",
                            "{",
                            "{\"a\":}",
                            "{\"a\":01}",
                            "{\"a\":+1}",
                            "{\"a\":1.}",
                            "{\"a\":1e}",
                            "{\"a\":truue}",
                            "{\"a\":1,}",
                            "{\"a\":[1,]}",
                            "{\"a\":1} false",
                            "{\"a\":1,\"skip\":\"\\q\"}",
                            "{\"a\":1,\"skip\":\"\\uD800\"}",
                            "{\"a\":1,\"skip\":\"\\uDC00\"}",
                            "{\"a\":1,\"skip\":\"\xc0\xaf\"}",
                            "{\"a\":1,\"skip\":\"\xed\xa0\x80\"}",
                            "{\"a\":1,\"skip\":\"\xf4\x90\x80\x80\"}",
                            "{\"a\":1,\"skip\":\"\xff\"}",
                            "{\"a\":1,\"skip\":\"line\nbreak\"}",
                            "{a:1}",
                            "{\"a\" 1}",
                            "{\"a\":1/*x*/}"};
    JparserHit hits[8];
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        const size_t size = strlen(inputs[i]);
        JparserResult result = jparser_project(plan, inputs[i], size, hits, 8);
        CHECK(result.status != JP_OK && result.status != JP_OUTPUT_FULL);
        CHECK(result.match_count == 0 && result.error_offset <= size);
    }
    CHECK(jparser_project(plan, "[]", 2, hits, 8).status == JP_ROOT_NOT_OBJECT);
    const char *valid = "{\"a\":[true,false,null,{\"x\":\"\\uD834\\uDD1E\"}]}";
    for (size_t end = 0; end < strlen(valid); ++end) {
        CHECK(jparser_project(plan, valid, end, hits, 8).status != JP_OK);
    }
    /* Numeric syntax, not a machine-number conversion/range contract. */
    const char *large_number = "{\"a\":1e9999}";
    CHECK(jparser_project(plan, large_number, strlen(large_number), hits, 8).status == JP_OK);
}

static void limits(JparserPlan *plan) {
    const char *input = "{\"a\":1,\"b\":2,\"a\":3}";
    JparserHit hit;
    JparserResult result = jparser_project(plan, input, strlen(input), &hit, 1);
    CHECK(result.status == JP_OUTPUT_FULL && result.match_count == 0);
    CHECK(result.required_capacity == 3);
    CHECK(jparser_project(plan, input, strlen(input), NULL, 0).status == JP_OUTPUT_FULL);
    const char *bad_tails[] = {"{\"a\":1,\"a\":2,\"skip\":[1,]}",
                               "{\"a\":1,\"a\":2,\"skip\":\"\\q\"}",
                               "{\"a\":1,\"a\":2,\"skip\":\"\xff\"}"};
    for (size_t i = 0; i < sizeof(bad_tails) / sizeof(bad_tails[0]); ++i) {
        for (size_t capacity = 0; capacity <= 1; ++capacity) {
            result = jparser_project(plan, bad_tails[i], strlen(bad_tails[i]),
                                     capacity == 0 ? NULL : &hit, capacity);
            CHECK(result.status == (i == 2 ? JP_INVALID_UTF8 : JP_INVALID_JSON));
            CHECK(result.match_count == 0 && result.required_capacity == 0);
        }
    }
    CHECK(jparser_project(plan, "{}", 2, NULL, 0).status == JP_OK);
    CHECK(jparser_project(NULL, "{}", 2, NULL, 0).status == JP_ARGUMENT);
    CHECK(jparser_project(plan, NULL, 1, NULL, 0).status == JP_ARGUMENT);
    CHECK(jparser_project(plan, "{}", 2, NULL, 1).status == JP_ARGUMENT);
    JparserPlan *other = NULL;
    const JparserKey duplicates[] = {{(const unsigned char *)"a", 1},
                                     {(const unsigned char *)"a", 1}};
    CHECK(jparser_plan_create(duplicates, 2, &other) == JP_DUPLICATE_QUERY && other == NULL);
    CHECK(jparser_plan_create(NULL, 1, &other) == JP_ARGUMENT);
    CHECK(jparser_plan_create(NULL, 0, &other) == JP_OK);
    CHECK(jparser_project(other, input, strlen(input), NULL, 0).status == JP_OK);
    jparser_plan_destroy(other);
    char nested[JP_MAX_DEPTH * 2 + 32];
    size_t cursor = 0;
    memcpy(nested, "{\"a\":", 5);
    cursor = 5;
    for (unsigned i = 1; i < JP_MAX_DEPTH; ++i)
        nested[cursor++] = '[';
    nested[cursor++] = '0';
    for (unsigned i = 1; i < JP_MAX_DEPTH; ++i)
        nested[cursor++] = ']';
    nested[cursor++] = '}';
    CHECK(jparser_project(plan, nested, cursor, &hit, 1).status == JP_OK);
    nested[5] = '{';
    /* Add one more container using a fresh bounded construction. */
    cursor = 5;
    for (unsigned i = 0; i < JP_MAX_DEPTH; ++i)
        nested[cursor++] = '[';
    nested[cursor++] = '0';
    for (unsigned i = 0; i < JP_MAX_DEPTH; ++i)
        nested[cursor++] = ']';
    nested[cursor++] = '}';
    CHECK(jparser_project(plan, nested, cursor, &hit, 1).status == JP_DEPTH_LIMIT);
}

static void bounded_buffers(JparserPlan *plan) {
    const long page = sysconf(_SC_PAGESIZE);
    CHECK(page > 512);
    unsigned char *mapping =
        mmap(NULL, (size_t)page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mapping != MAP_FAILED);
    CHECK(mprotect(mapping + page, (size_t)page, PROT_NONE) == 0);
    for (size_t padding = 0; padding < 96; ++padding) {
        char text[256];
        memset(text, ' ', padding);
        const char *json = "{\"a\":\"a\\\\\\\"b\",\"x\":{\"c\":[1,2]}}";
        const size_t size = padding + strlen(json);
        memcpy(text + padding, json, strlen(json));
        unsigned char *input = mapping + page - size;
        memcpy(input, text, size);
        JparserHit hits[2];
        JparserResult result = jparser_project(plan, input, size, hits, 2);
        CHECK(result.status == JP_OK && result.match_count == 1);
        CHECK(memcmp(input, text, size) == 0);
        CHECK(result.missing_mask == 30);
    }
    const char *truncations[] = {"{\"a\":\"\xf0\x9d\x84\x9e\"}", "{\"a\":\"\\uD834\\uDD1E\"}",
                                 "{\"a\":\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"}",
                                 "{\"a\":1,\"x\":\"\xc2\xa2\xe2\x82\xac\"}"};
    for (size_t i = 0; i < sizeof(truncations) / sizeof(truncations[0]); ++i) {
        for (size_t end = 0; end < strlen(truncations[i]); ++end) {
            unsigned char *input = mapping + page - end;
            memcpy(input, truncations[i], end);
            JparserHit hit;
            JparserResult result = jparser_project(plan, input, end, &hit, 1);
            CHECK(result.status == JP_INVALID_JSON || result.status == JP_INVALID_UTF8);
            CHECK(result.match_count == 0 && result.error_offset <= end);
        }
    }
    CHECK(munmap(mapping, (size_t)page * 2) == 0);
}

static void vector_boundaries(JparserPlan *plan) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char *mapping =
        mmap(NULL, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mapping != MAP_FAILED);
    CHECK(mprotect(mapping + page, page, PROT_NONE) == 0);
    for (size_t width = 0; width < 160; ++width) {
        const size_t size = width + 8;
        unsigned char *input = mapping + page - size;
        memcpy(input, "{\"a\":\"", 6);
        memset(input + 6, 'x', width);
        memcpy(input + 6 + width, "\"}", 2);
        JparserHit hit;
        CHECK(jparser_project(plan, input, size, &hit, 1).status == JP_OK);
        CHECK(hit.offset == 5 && hit.length == width + 2);
        for (size_t pos = 0; pos < width; ++pos) {
            const unsigned char stops[] = {0, 0x1f, '"', '\\', 0x80, 0xff};
            for (size_t i = 0; i < sizeof(stops); ++i) {
                input[6 + pos] = stops[i];
                CHECK(jparser_project(plan, input, size, &hit, 1).status != JP_OK);
            }
            input[6 + pos] = 'x';
        }
    }
    CHECK(munmap(mapping, page * 2) == 0);
}

static void escapeRuns(JparserPlan *plan) {
    const struct {
        const char *body;
        JparserStatus status;
        size_t error;
    } kCases[] = {
        {"\\\"\\\\\\/\\b\\f\\n\\r\\t", JP_OK, 0},
        {"\\u0061\\u0000\\uD834\\uDD1E", JP_OK, 0},
        {"\\n\\t\xc2\xa2\\r", JP_OK, 0},
        {"\\n\\t\\q", JP_INVALID_JSON, 4},
        {"\\u0061\\uD800\\u0062", JP_INVALID_JSON, 6},
        {"\\n\\uDC00", JP_INVALID_JSON, 2},
        {"\\n\\t\xff", JP_INVALID_UTF8, 4},
        {"\\n\\t\037", JP_INVALID_JSON, 4},
        {"\\n\\t\\u12", JP_INVALID_JSON, 4},
    };
    const size_t kPage = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char *mapping =
        mmap(NULL, kPage * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mapping != MAP_FAILED);
    CHECK(mprotect(mapping + kPage, kPage, PROT_NONE) == 0);
    for (size_t prefix = 0; prefix < 96; ++prefix) {
        for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); ++i) {
            char text[256];
            memcpy(text, "{\"a\":\"", 6);
            memset(text + 6, 'x', prefix);
            const size_t kBody = strlen(kCases[i].body);
            memcpy(text + 6 + prefix, kCases[i].body, kBody);
            memcpy(text + 6 + prefix + kBody, "\",\"a\":null}", 11);
            const size_t kSize = 17 + prefix + kBody;
            unsigned char *input = mapping + kPage - kSize;
            memcpy(input, text, kSize);
            CHECK(mprotect(mapping, kPage, PROT_READ) == 0);
            for (size_t capacity = 0; capacity <= 2; ++capacity) {
                JparserHit hits[2];
                JparserResult result =
                    jparser_project(plan, input, kSize, capacity ? hits : NULL, capacity);
                if (kCases[i].status == JP_OK) {
                    CHECK(result.status == (capacity < 2 ? JP_OUTPUT_FULL : JP_OK));
                    CHECK(result.required_capacity == 2);
                    CHECK(result.match_count == (capacity < 2 ? 0 : 2));
                    if (capacity == 2) {
                        CHECK(hits[0].key_id == 0 && hits[0].kind == JP_STRING);
                        CHECK(hits[0].offset == 5 && hits[0].length == prefix + kBody + 2);
                        CHECK(memcmp(input + hits[0].offset, text + 5, hits[0].length) == 0);
                        CHECK(hits[1].key_id == 0 && hits[1].kind == JP_NULL);
                        CHECK(hits[1].offset == kSize - 5 && hits[1].length == 4);
                        CHECK(result.missing_mask == 30 && result.monotone);
                    }
                } else {
                    CHECK(result.status == kCases[i].status);
                    CHECK(result.error_offset == 6 + prefix + kCases[i].error);
                    CHECK(result.match_count == 0 && result.required_capacity == 0);
                }
                CHECK(memcmp(input, text, kSize) == 0);
            }
            CHECK(mprotect(mapping, kPage, PROT_READ | PROT_WRITE) == 0);
        }
    }
    CHECK(munmap(mapping, kPage * 2) == 0);
}

static void simpleEscapeMatrix(JparserPlan *plan) {
    unsigned char text[] = {'{', '"', 'a', '"', ':', '"', '\\', 0, '"', '}'};
    const size_t kPage = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char *mapping =
        mmap(NULL, kPage * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mapping != MAP_FAILED);
    CHECK(mprotect(mapping + kPage, kPage, PROT_NONE) == 0);
    const size_t kCuts[] = {7, 8, sizeof(text)};
    for (unsigned byte = 0; byte <= 255; ++byte) {
        text[7] = (unsigned char)byte;
        const int kSimple = byte == '"' || byte == '\\' || byte == '/' || byte == 'b' ||
                            byte == 'f' || byte == 'n' || byte == 'r' || byte == 't';
        for (size_t cut = 0; cut < sizeof(kCuts) / sizeof(kCuts[0]); ++cut) {
            const size_t kSize = kCuts[cut];
            const int kValid = kSimple && kSize == sizeof(text);
            unsigned char *input = mapping + kPage - kSize;
            memcpy(input, text, kSize);
            CHECK(mprotect(mapping, kPage, PROT_READ) == 0);
            for (size_t capacity = 0; capacity <= 1; ++capacity) {
                JparserHit hit;
                const JparserResult kResult =
                    jparser_project(plan, input, kSize, capacity ? &hit : NULL, capacity);
                CHECK(kResult.status ==
                      (kValid ? (capacity ? JP_OK : JP_OUTPUT_FULL) : JP_INVALID_JSON));
                CHECK(kResult.match_count == (kValid && capacity ? 1 : 0));
                CHECK(kResult.required_capacity == (kValid ? 1 : 0));
                if (!kValid)
                    CHECK(kResult.error_offset == (kSimple && kSize == 8 ? 8 : 6));
                else if (capacity) {
                    CHECK(hit.key_id == 0 && hit.kind == JP_STRING);
                    CHECK(hit.offset == 5 && hit.length == 4);
                }
                CHECK(memcmp(input, text, kSize) == 0);
            }
            CHECK(mprotect(mapping, kPage, PROT_READ | PROT_WRITE) == 0);
        }
    }
    CHECK(munmap(mapping, kPage * 2) == 0);
}

static void query_boundaries(void) {
    JparserPlan *plan = NULL;
    unsigned char names[JP_MAX_KEYS];
    JparserKey keys[JP_MAX_KEYS];
    for (size_t i = 0; i < JP_MAX_KEYS; ++i) {
        names[i] = (unsigned char)i;
        keys[i] = (JparserKey){names + i, 1};
    }
    CHECK(jparser_plan_create(keys, JP_MAX_KEYS, &plan) == JP_OK);
    CHECK(jparser_project(plan, "{}", 2, NULL, 0).missing_mask == UINT64_MAX);
    JparserHit hit;
    const char *input = "{\"?\":0}";
    JparserResult result = jparser_project(plan, input, strlen(input), &hit, 1);
    CHECK(result.status == JP_OK && hit.key_id == 63);
    CHECK(result.missing_mask == UINT64_MAX / 2);
    jparser_plan_destroy(plan);
    CHECK(jparser_plan_create(keys, JP_MAX_KEYS + 1, &plan) == JP_QUERY_LIMIT);
    CHECK(plan == NULL);
    unsigned char long_key[JP_MAX_KEY_BYTES];
    memset(long_key, 'x', sizeof(long_key));
    JparserKey key = {long_key, sizeof(long_key)};
    char document[JP_MAX_KEY_BYTES + 6];
    const size_t lengths[] = {63, 64, JP_MAX_KEY_BYTES};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        key.length = lengths[i];
        CHECK(jparser_plan_create(&key, 1, &plan) == JP_OK);
        memcpy(document, "{\"", 2);
        memcpy(document + 2, long_key, key.length);
        memcpy(document + 2 + key.length, "\":0}", 4);
        result = jparser_project(plan, document, key.length + 6, &hit, 1);
        CHECK(result.status == JP_OK && result.match_count == 1 && result.missing_mask == 0);
        CHECK(hit.key_id == 0 && hit.kind == JP_NUMBER);
        CHECK(hit.offset == key.length + 4 && hit.length == 1);
        document[2] = 'y';
        result = jparser_project(plan, document, key.length + 6, &hit, 1);
        CHECK(result.status == JP_OK && result.match_count == 0 && result.missing_mask == 1);
        jparser_plan_destroy(plan);
    }
    ++key.length;
    CHECK(jparser_plan_create(&key, 1, &plan) == JP_QUERY_LIMIT && plan == NULL);
    key = (JparserKey){(const unsigned char *)"\xc0\xaf", 2};
    CHECK(jparser_plan_create(&key, 1, &plan) == JP_INVALID_UTF8 && plan == NULL);
}

int main(void) {
    JparserPlan *plan = make_plan();
    projection_and_order(plan);
    unicode_queries();
    invalid_documents(plan);
    limits(plan);
    bounded_buffers(plan);
    vector_boundaries(plan);
    escapeRuns(plan);
    simpleEscapeMatrix(plan);
    query_boundaries();
    jparser_plan_destroy(plan);
    jparser_plan_destroy(NULL);
    printf("{\"status\":\"passed\",\"checks\":%u,\"backend\":\"%s\"}\n", checks,
           jparser_scan_backend());
    return 0;
}
