#include "jp_internal.h"

#include <stdlib.h>
#include <string.h>

static uint32_t transition(const JparserPlan *plan, uint32_t state, unsigned char byte) {
    if (state == 0)
        return plan->root[byte];
    for (uint32_t edge = plan->nodes[state].edge; edge != JP_NONE; edge = plan->edges[edge].next) {
        if (plan->edges[edge].byte == byte)
            return plan->edges[edge].target;
    }
    return JP_NONE;
}

static uint32_t append_byte(JparserPlan *plan, uint32_t state, unsigned char byte) {
    uint32_t next = transition(plan, state, byte);
    if (next != JP_NONE)
        return next;
    next = plan->node_count++;
    const uint32_t edge = plan->edge_count++;
    plan->edges[edge] = (JpEdge){plan->nodes[state].edge, next, byte};
    plan->nodes[state].edge = edge;
    if (state == 0)
        plan->root[byte] = next;
    return next;
}

static JparserStatus query_size(const JparserKey *keys, size_t count, size_t *total) {
    if (count > JP_MAX_KEYS)
        return JP_QUERY_LIMIT;
    if (count != 0 && keys == NULL)
        return JP_ARGUMENT;
    *total = 0;
    for (size_t key = 0; key < count; ++key) {
        if (keys[key].length > JP_MAX_KEY_BYTES - *total)
            return JP_QUERY_LIMIT;
        if (keys[key].bytes == NULL && keys[key].length != 0)
            return JP_ARGUMENT;
        for (size_t pos = 0; pos < keys[key].length;) {
            const size_t width = jp_utf8_width(keys[key].bytes + pos, keys[key].length - pos);
            if (width == 0)
                return JP_INVALID_UTF8;
            pos += width;
        }
        *total += keys[key].length;
    }
    return JP_OK;
}

typedef struct JpWords {
    uint64_t first;
    uint64_t last;
} JpWords;

static JpWords loadWords(const unsigned char *text, size_t length) {
    JpWords words = {0, 0};
    /* Overlapping start/end loads cover every byte without reading padding. */
    if (length >= 8) {
        memcpy(&words.first, text, 8);
        memcpy(&words.last, text + length - 8, 8);
    } else if (length >= 4) {
        uint32_t first, last;
        memcpy(&first, text, 4);
        memcpy(&last, text + length - 4, 4);
        words = (JpWords){first, last};
    } else if (length >= 2) {
        uint16_t first, last;
        memcpy(&first, text, 2);
        memcpy(&last, text + length - 2, 2);
        words = (JpWords){first, last};
    } else if (length == 1) {
        words = (JpWords){text[0], text[0]};
    }
    return words;
}

static uint32_t lookupShort(const JparserPlan *plan, const unsigned char *text, size_t length) {
    const size_t kBegin = plan->short_begin[length];
    const size_t kEnd = plan->short_begin[length + 1];
    if (kBegin == kEnd)
        return JP_NONE;
    const JpWords kWords = loadWords(text, length);
    for (size_t i = kBegin; i < kEnd; ++i) {
        if (plan->short_first[i] == kWords.first && plan->short_last[i] == kWords.last)
            return plan->short_ids[i];
    }
    return JP_NONE;
}

static JparserStatus create_plan(JparserAllocator *pool, const JparserKey *keys, size_t count,
                                 JparserPlan **out_plan) {
    if (out_plan == NULL)
        return JP_ARGUMENT;
    *out_plan = NULL;
    size_t total;
    JparserStatus status = query_size(keys, count, &total);
    if (status != JP_OK)
        return status;
    uint16_t short_begin[JP_SHORT_BYTES + 2] = {0};
    for (size_t key = 0; key < count; ++key) {
        if (keys[key].length <= JP_SHORT_BYTES)
            ++short_begin[keys[key].length + 1];
    }
    for (size_t length = 1; length <= JP_SHORT_BYTES + 1; ++length)
        short_begin[length] += short_begin[length - 1];
    const size_t kShortCount = short_begin[JP_SHORT_BYTES + 1];
    const size_t kNeeded = sizeof(JparserPlan) +
                           kShortCount * (2 * sizeof(uint64_t) + sizeof(uint32_t)) +
                           (total + 1) * sizeof(JpNode) + total * sizeof(JpEdge);
    size_t allocated = 1024;
    while (allocated < kNeeded)
        allocated *= 2;
    JparserBlock block = {0};
    JparserPlan *plan;
    if (pool != NULL) {
        status = jparser_allocator_acquire(pool, allocated, &block);
        if (status != JP_OK)
            return status;
        plan = jparser_allocator_data(pool, &block);
        memset(plan, 0, kNeeded);
        plan->allocation = block;
    } else {
        plan = calloc(1, allocated);
    }
    if (plan == NULL)
        return JP_NO_MEMORY;
    plan->allocated = allocated;
    plan->short_first = (uint64_t *)(plan + 1);
    plan->short_last = plan->short_first + kShortCount;
    plan->short_ids = (uint32_t *)(plan->short_last + kShortCount);
    plan->nodes = (JpNode *)(plan->short_ids + kShortCount);
    plan->edges = (JpEdge *)(plan->nodes + total + 1);
    memcpy(plan->short_begin, short_begin, sizeof(short_begin));
    plan->node_count = 1;
    plan->all_keys = count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
    for (size_t i = 0; i < 256; ++i)
        plan->root[i] = JP_NONE;
    for (size_t i = 0; i <= total; ++i)
        plan->nodes[i] = (JpNode){JP_NONE, JP_NONE};
    for (size_t key = 0; key < count; ++key) {
        uint32_t state = 0;
        for (size_t pos = 0; pos < keys[key].length; ++pos)
            state = append_byte(plan, state, keys[key].bytes[pos]);
        if (plan->nodes[state].accept != JP_NONE) {
            jparser_plan_destroy(plan);
            return JP_DUPLICATE_QUERY;
        }
        plan->nodes[state].accept = (uint32_t)key;
        if (keys[key].length <= JP_SHORT_BYTES) {
            const size_t kSlot = short_begin[keys[key].length]++;
            const JpWords kWords = loadWords(keys[key].bytes, keys[key].length);
            plan->short_first[kSlot] = kWords.first;
            plan->short_last[kSlot] = kWords.last;
            plan->short_ids[kSlot] = (uint32_t)key;
        }
        if (keys[key].length < 64)
            plan->lengths |= UINT64_C(1) << keys[key].length;
        if (keys[key].length > plan->max_length)
            plan->max_length = keys[key].length;
    }
    *out_plan = plan;
    return JP_OK;
}

JparserStatus jparser_plan_create(const JparserKey *keys, size_t count, JparserPlan **out_plan) {
    return create_plan(NULL, keys, count, out_plan);
}

JparserStatus jparser_plan_create_in(JparserAllocator *pool, const JparserKey *keys, size_t count,
                                     JparserPlan **out_plan) {
    if (pool == NULL) {
        if (out_plan != NULL)
            *out_plan = NULL;
        return JP_ARGUMENT;
    }
    return create_plan(pool, keys, count, out_plan);
}

void jparser_plan_destroy(JparserPlan *plan) {
    if (plan != NULL && plan->allocation.owner != NULL) {
        JparserBlock block = plan->allocation;
        jparser_allocator_release(block.owner, &block);
    } else {
        free(plan);
    }
}

size_t jparser_plan_bytes(const JparserPlan *plan) {
    return plan == NULL ? 0 : plan->allocated;
}

static uint32_t feed_codepoint(const JparserPlan *plan, uint32_t state, uint32_t cp) {
    unsigned char bytes[4];
    size_t count;
    if (cp < 0x80) {
        bytes[0] = (unsigned char)cp;
        count = 1;
    } else if (cp < 0x800) {
        bytes[0] = (unsigned char)(0xc0 | (cp >> 6));
        bytes[1] = (unsigned char)(0x80 | (cp & 63));
        count = 2;
    } else if (cp < 0x10000) {
        bytes[0] = (unsigned char)(0xe0 | (cp >> 12));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 63));
        bytes[2] = (unsigned char)(0x80 | (cp & 63));
        count = 3;
    } else {
        bytes[0] = (unsigned char)(0xf0 | (cp >> 18));
        bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 63));
        bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 63));
        bytes[3] = (unsigned char)(0x80 | (cp & 63));
        count = 4;
    }
    for (size_t i = 0; i < count && state != JP_NONE; ++i)
        state = transition(plan, state, bytes[i]);
    return state;
}

uint32_t jp_lookup(const JparserPlan *plan, const unsigned char *text, size_t length, int escaped) {
    if (!escaped &&
        (length > plan->max_length || (length < 64 && !(plan->lengths & (UINT64_C(1) << length)))))
        return JP_NONE;
    if (!escaped && length <= JP_SHORT_BYTES)
        return lookupShort(plan, text, length);
    if (escaped && length > plan->max_length * 6)
        return JP_NONE;
    uint32_t state = 0;
    for (size_t pos = 0; pos < length;) {
        if (escaped && text[pos] == '\\') {
            uint32_t cp;
            const size_t width = jp_escape(text + pos, length - pos, &cp);
            if (width == 0)
                return JP_NONE;
            state = feed_codepoint(plan, state, cp);
            pos += width;
        } else {
            state = transition(plan, state, text[pos++]);
        }
        if (state == JP_NONE)
            return JP_NONE;
    }
    return plan->nodes[state].accept;
}

const char *jparser_status_string(JparserStatus status) {
    switch (status) {
    case JP_OK:
        return "ok";
    case JP_ARGUMENT:
        return "invalid argument";
    case JP_QUERY_LIMIT:
        return "query limit";
    case JP_DUPLICATE_QUERY:
        return "duplicate query key";
    case JP_NO_MEMORY:
        return "allocation failed";
    case JP_INVALID_JSON:
        return "invalid JSON syntax";
    case JP_INVALID_UTF8:
        return "invalid UTF-8";
    case JP_ROOT_NOT_OBJECT:
        return "root is not an object";
    case JP_DEPTH_LIMIT:
        return "container depth limit";
    case JP_OUTPUT_FULL:
        return "insufficient hit capacity";
    case JP_ALLOCATOR_LIMIT:
        return "allocator capacity or generation limit";
    case JP_BUSY:
        return "allocator still owns live blocks";
    }
    return "unknown status";
}
