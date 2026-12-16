#include "simdjson_reference.h"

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

static void compare(JparserPlan *plan, JpBenchSimdjson *reference, const char *text, int valid) {
    const size_t length = strlen(text);
    char *input = calloc(1, length + 64);
    CHECK(input != NULL);
    memcpy(input, text, length);
    JparserHit actual[16], expected[16];
    JparserResult a = jparser_project(plan, input, length, actual, 16);
    JparserResult b = jpbProjectReference(reference, input, length, length + 64, expected, 16);
    CHECK((a.status == JP_OK) == valid && (b.status == JP_OK) == valid);
    if (valid) {
        CHECK(a.match_count == b.match_count && a.missing_mask == b.missing_mask);
        CHECK(a.monotone == b.monotone);
        for (size_t i = 0; i < a.match_count; ++i) {
            CHECK(actual[i].key_id == expected[i].key_id);
            CHECK(actual[i].kind == expected[i].kind);
            CHECK(actual[i].offset == expected[i].offset);
            CHECK(actual[i].length == expected[i].length);
        }
    }
    CHECK(memcmp(input, text, length) == 0);
    free(input);
}

int main(void) {
    const JparserKey keys[] = {{(const unsigned char *)"a", 1},
                               {(const unsigned char *)"b", 1},
                               {(const unsigned char *)"music_\xf0\x9d\x84\x9e", 10}};
    JparserPlan *plan = NULL;
    CHECK(jparser_plan_create(keys, 3, &plan) == JP_OK);
    JpBenchSimdjson *reference = jpbCreateReference(keys, 3);
    CHECK(reference != NULL);
    jpbResetReference(NULL);
    CHECK(jpbReferenceCapacity(reference) == 0);
    const char *valid[] = {"{}",
                           "{\"a\":null,\"a\":1.0,\"a\":\"\",\"b\":true}",
                           "{\"b\":false,\"a\":[1,{\"a\":2}],\"nested\":{\"a\":3}}",
                           "{\"\\u0061\":123  ,\"b\": { \"x\":1}  }",
                           "{\"music_\\uD834\\uDD1E\":\"value\",\"b\":\"\\\"a\\\":0\"}",
                           "{\"skip\":\"\xe2\x82\xac\", \"a\":-2.1e+10,\"a\":0}",
                           "{\"skip\":{\"inner\":[null,false,true]},\"b\":{},\"a\":[]}"};
    const char *invalid[] = {"{\"a\":1,\"skip\":\"\\q\"}",
                             "{\"a\":1,\"skip\":01}",
                             "{\"a\":1,\"skip\":truue}",
                             "{\"a\":1,\"skip\":[1,]}",
                             "{\"a\":1} false",
                             "{\"a\":1,\"skip\":\"\xff\"}",
                             "{\"a\":1,\"skip\":\"\\ud800\"}",
                             "{\"a\":1",
                             "[]",
                             ""};
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); ++i) {
        compare(plan, reference, valid[i], 1);
        CHECK(jpbReferenceCapacity(reference) > 0);
        jpbResetReference(reference);
        CHECK(jpbReferenceCapacity(reference) == 0);
        compare(plan, reference, valid[i], 1);
    }
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        compare(plan, reference, invalid[i], 0);
        jpbResetReference(reference);
        CHECK(jpbReferenceCapacity(reference) == 0);
    }
    jpbDestroyReference(reference);
    jparser_plan_destroy(plan);
    puts("{\"status\":\"passed\",\"reference\":\"full-validation-then-raw-spans\"}");
    return 0;
}
