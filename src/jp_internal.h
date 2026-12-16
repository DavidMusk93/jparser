#ifndef CF_JP_INTERNAL_H
#define CF_JP_INTERNAL_H

#include "jparser.h"
#include "jparser_alloc.h"
#include <stdint.h>

#define JP_NONE UINT32_MAX

typedef struct JpNode {
    uint32_t edge;
    uint32_t accept;
} JpNode;

typedef struct JpEdge {
    uint32_t next;
    uint32_t target;
    unsigned char byte;
} JpEdge;

#define JP_SHORT_BYTES 16

struct JparserPlan {
    uint32_t root[256];
    uint64_t *short_first;
    uint64_t *short_last;
    uint32_t *short_ids;
    uint16_t short_begin[JP_SHORT_BYTES + 2];
    JpNode *nodes;
    JpEdge *edges;
    size_t allocated;
    size_t max_length;
    uint64_t lengths;
    uint64_t all_keys;
    uint32_t node_count;
    uint32_t edge_count;
    JparserBlock allocation;
};

typedef struct JpString {
    size_t offset;
    size_t length;
    int escaped;
} JpString;

typedef struct JpContext {
    const unsigned char *input;
    size_t length;
    size_t pos;
    const JparserPlan *plan;
    JparserHit *hits;
    size_t capacity;
    size_t required;
    uint64_t seen;
    uint32_t last_key;
    int monotone;
    JparserStatus error;
    size_t error_offset;
} JpContext;

size_t jp_utf8_width(const unsigned char *text, size_t available);
size_t jp_escape(const unsigned char *text, size_t available, uint32_t *codepoint);
int jp_string(JpContext *ctx, JpString *span);
uint32_t jp_lookup(const JparserPlan *plan, const unsigned char *text, size_t length, int escaped);
int jp_fail(JpContext *ctx, JparserStatus error);

#endif
