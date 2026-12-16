#define _GNU_SOURCE
#include "../src/jp_internal.h"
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

static size_t appendName(unsigned char *document, size_t pos, const JparserKey *key, int escaped) {
    static const char kHex[] = "0123456789abcdef";
    document[pos++] = '"';
    for (size_t i = 0; i < key->length; ++i) {
        const unsigned char kByte = key->bytes[i];
        if (kByte < 0x20 || kByte == '"' || kByte == '\\' || (escaped && kByte < 0x80)) {
            memcpy(document + pos, "\\u00", 4);
            pos += 4;
            document[pos++] = (unsigned char)kHex[kByte >> 4];
            document[pos++] = (unsigned char)kHex[kByte & 15];
        } else {
            document[pos++] = kByte;
        }
    }
    document[pos++] = '"';
    return pos;
}

static void checkResult(const JparserPlan *plan, const unsigned char *document, size_t size,
                        const JparserHit *expected, size_t count, uint64_t missing, int monotone) {
    JparserHit hits[JP_MAX_KEYS + 2];
    for (size_t capacity = 0; capacity <= count + 1; ++capacity) {
        const JparserResult kResult =
            jparser_project(plan, document, size, capacity ? hits : NULL, capacity);
        CHECK(kResult.status == (capacity < count ? JP_OUTPUT_FULL : JP_OK));
        CHECK(kResult.required_capacity == count);
        CHECK(kResult.match_count == (capacity < count ? 0 : count));
        if (capacity >= count) {
            CHECK(kResult.missing_mask == missing && kResult.monotone == monotone);
            for (size_t i = 0; i < count; ++i) {
                CHECK(hits[i].key_id == expected[i].key_id);
                CHECK(hits[i].kind == expected[i].kind);
                CHECK(hits[i].offset == expected[i].offset && hits[i].length == expected[i].length);
            }
        }
    }
}

static void queryOrders(void) {
    for (size_t count = 0; count <= JP_MAX_KEYS; ++count) {
        for (unsigned order = 0; order < 2; ++order) {
            JparserKey keys[JP_MAX_KEYS];
            unsigned char *owned[JP_MAX_KEYS];
            for (size_t i = 0; i < count; ++i) {
                const size_t kSlot = order ? (i * 17) % JP_MAX_KEYS : JP_MAX_KEYS - i - 1;
                const size_t kLength = 1 + kSlot % 17;
                owned[i] = malloc(kLength);
                CHECK(owned[i] != NULL);
                memset(owned[i], 'x', kLength);
                owned[i][kLength - 1] = (unsigned char)('!' + kSlot);
                keys[i] = (JparserKey){owned[i], kLength};
            }
            JparserPlan *plan = NULL;
            CHECK(jparser_plan_create(keys, count, &plan) == JP_OK);
            unsigned char document[8192];
            JparserHit expected[JP_MAX_KEYS + 1];
            size_t pos = 0;
            document[pos++] = '{';
            for (size_t i = 0; i < count; ++i) {
                const size_t kId = count - i - 1;
                if (i != 0)
                    document[pos++] = ',';
                pos = appendName(document, pos, &keys[kId], (int)(i & 1));
                document[pos++] = ':';
                expected[i] = (JparserHit){(uint32_t)kId, JP_NUMBER, pos, 1};
                document[pos++] = '0';
            }
            if (count != 0) {
                document[pos++] = ',';
                pos = appendName(document, pos, &keys[0], 1);
                document[pos++] = ':';
                expected[count] = (JparserHit){0, JP_NULL, pos, 4};
                memcpy(document + pos, "null", 4);
                pos += 4;
            }
            document[pos++] = '}';
            for (size_t i = 0; i < count; ++i) {
                memset(owned[i], 'z', keys[i].length);
                free(owned[i]);
            }
            const size_t kMatched = count ? count + 1 : 0;
            checkResult(plan, document, pos, expected, kMatched, 0, count <= 1);
            const uint64_t kAll = count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
            checkResult(plan, (const unsigned char *)"{}", 2, expected, 0, kAll, 1);
            jparser_plan_destroy(plan);
        }
    }
}

static void shortBoundaries(void) {
    for (size_t length = 0; length <= 17; ++length) {
        unsigned char *query = malloc(length ? length : 1);
        CHECK(query != NULL);
        memset(query, 'k', length);
        const JparserKey key = {length ? query : NULL, length};
        JparserPlan *plan = NULL;
        CHECK(jparser_plan_create(&key, 1, &plan) == JP_OK);
        unsigned char *text = malloc(length ? length : 1);
        CHECK(text != NULL);
        memcpy(text, query, length);
        CHECK(jp_lookup(plan, length ? text : NULL, length, 0) == 0);
        for (size_t i = 0; i < length; ++i) {
            text[i] = 'l';
            CHECK(jp_lookup(plan, text, length, 0) == JP_NONE);
            text[i] = 'k';
        }
        unsigned char document[256];
        document[0] = '{';
        size_t pos = appendName(document, 1, &key, 0);
        document[pos++] = ':';
        const JparserHit kExpected = {0, JP_TRUE, pos, 4};
        memcpy(document + pos, "true}", 5);
        pos += 5;
        checkResult(plan, document, pos, &kExpected, 1, 0, 1);
        const size_t kPage = (size_t)sysconf(_SC_PAGESIZE);
        unsigned char *mapping =
            mmap(NULL, kPage * 3, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(mapping != MAP_FAILED);
        CHECK(mprotect(mapping + kPage, kPage, PROT_READ | PROT_WRITE) == 0);
        for (size_t cut = 0; cut <= pos; ++cut) {
            unsigned char *input = mapping + kPage * 2 - cut;
            memcpy(input, document, cut);
            CHECK(mprotect(mapping + kPage, kPage, PROT_READ) == 0);
            JparserHit hit;
            const JparserResult kResult = jparser_project(plan, input, cut, &hit, 1);
            CHECK(kResult.status == (cut == pos ? JP_OK : JP_INVALID_JSON));
            CHECK(kResult.error_offset <= cut);
            CHECK(memcmp(input, document, cut) == 0);
            CHECK(mprotect(mapping + kPage, kPage, PROT_READ | PROT_WRITE) == 0);
        }
        memcpy(mapping + kPage, document, pos);
        CHECK(mprotect(mapping + kPage, kPage, PROT_READ) == 0);
        checkResult(plan, mapping + kPage, pos, &kExpected, 1, 0, 1);
        CHECK(mprotect(mapping + kPage, kPage, PROT_READ | PROT_WRITE) == 0);
        unsigned char *end = mapping + kPage * 2 - length;
        memcpy(end, query, length);
        CHECK(mprotect(mapping + kPage, kPage, PROT_READ) == 0);
        CHECK(jp_lookup(plan, end, length, 0) == 0);
        CHECK(munmap(mapping, kPage * 3) == 0);
        free(text);
        free(query);
        jparser_plan_destroy(plan);
    }
}

static void decodedIdentities(void) {
    const unsigned char kNul[] = {'x', 0, 'y'};
    const JparserKey kKeys[] = {
        {NULL, 0},
        {(const unsigned char *)"a", 1},
        {(const unsigned char *)"ab", 2},
        {(const unsigned char *)"abcdefg", 7},
        {(const unsigned char *)"abcdefgh", 8},
        {(const unsigned char *)"abcdefghX", 9},
        {(const unsigned char *)"abcdefghY", 9},
        {(const unsigned char *)"abcdefghijklmnop", 16},
        {(const unsigned char *)"abcdefghijklmnopq", 17},
        {kNul, sizeof(kNul)},
        {(const unsigned char *)"\"\\\n", 3},
        {(const unsigned char *)"\xc2\xa2\xe2\x82\xac", 5},
        {(const unsigned char *)"\xf0\x9d\x84\x9e", 4},
    };
    JparserPlan *plan = NULL;
    const size_t kCount = sizeof(kKeys) / sizeof(kKeys[0]);
    CHECK(jparser_plan_create(kKeys, kCount, &plan) == JP_OK);
    for (unsigned escaped = 0; escaped < 2; ++escaped) {
        unsigned char document[2048];
        JparserHit expected[JP_MAX_KEYS + 1];
        size_t pos = 1;
        document[0] = '{';
        for (size_t i = 0; i < kCount; ++i) {
            if (i != 0)
                document[pos++] = ',';
            pos = appendName(document, pos, &kKeys[i], (int)escaped);
            document[pos++] = ':';
            expected[i] = (JparserHit){(uint32_t)i, JP_ARRAY, pos, 2};
            memcpy(document + pos, "[]", 2);
            pos += 2;
        }
        document[pos++] = '}';
        checkResult(plan, document, pos, expected, kCount, 0, 1);
    }
    const char *decoys = "{\"prefix_a\":0,\"ax\":0,\"nested\":{\"a\":2},\"s\":\"\\\"a\\\":3\","
                         "\"\\uD834\\uDD1E\":null,\"\\u0061\":true}";
    JparserHit hits[2];
    const JparserResult kResult = jparser_project(plan, decoys, strlen(decoys), hits, 2);
    CHECK(kResult.status == JP_OK && kResult.match_count == 2 && !kResult.monotone);
    CHECK(hits[0].key_id == 12 && hits[0].kind == JP_NULL);
    CHECK(hits[1].key_id == 1 && hits[1].kind == JP_TRUE);
    jparser_plan_destroy(plan);
}

int main(void) {
    queryOrders();
    shortBoundaries();
    decodedIdentities();
    printf("{\"status\":\"passed\",\"suite\":\"matcher\",\"checks\":%u}\n", checks);
    return 0;
}
