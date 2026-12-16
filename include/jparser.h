#ifndef CF_JPARSER_H
#define CF_JPARSER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { JP_MAX_KEYS = 64, JP_MAX_KEY_BYTES = 4096, JP_MAX_DEPTH = 128 };

typedef enum JparserStatus {
    JP_OK = 0,
    JP_ARGUMENT,
    JP_QUERY_LIMIT,
    JP_DUPLICATE_QUERY,
    JP_NO_MEMORY,
    JP_INVALID_JSON,
    JP_INVALID_UTF8,
    JP_ROOT_NOT_OBJECT,
    JP_DEPTH_LIMIT,
    JP_OUTPUT_FULL,
    JP_ALLOCATOR_LIMIT,
    JP_BUSY
} JparserStatus;

typedef enum JparserKind {
    JP_STRING = 1,
    JP_NUMBER,
    JP_OBJECT,
    JP_ARRAY,
    JP_TRUE,
    JP_FALSE,
    JP_NULL
} JparserKind;

typedef struct JparserKey {
    const unsigned char *bytes;
    size_t length;
} JparserKey;

typedef struct JparserHit {
    uint32_t key_id;
    JparserKind kind;
    size_t offset;
    size_t length;
} JparserHit;

typedef struct JparserResult {
    JparserStatus status;
    size_t error_offset;
    size_t match_count;
    size_t required_capacity;
    uint64_t missing_mask;
    int monotone;
} JparserResult;

typedef struct JparserPlan JparserPlan;
typedef struct JparserAllocator JparserAllocator;

/* Compile decoded, case-sensitive UTF-8 names into one owned immutable slab.
 * Embedded NUL is supported. Duplicate query names are rejected. */
extern JparserStatus jparser_plan_create(const JparserKey *keys, size_t count,
                                         JparserPlan **out_plan);
/* The pool must outlive this plan; destruction returns its buddy lease.
 * Projection remains allocation-free and the completed plan is immutable. */
extern JparserStatus jparser_plan_create_in(JparserAllocator *pool, const JparserKey *keys,
                                            size_t count, JparserPlan **out_plan);
extern void jparser_plan_destroy(JparserPlan *plan);
extern size_t jparser_plan_bytes(const JparserPlan *plan);

/* Project every selected top-level occurrence, in input order, without a DOM.
 * Input and hits must be non-overlapping valid spans. No padding/NUL is needed.
 * Hits borrow original input bytes, including string quotes/container brackets.
 * All JSON syntax and string Unicode is checked; numbers are not converted or
 * range-limited. A top-level object is required. No allocations occur here.
 *
 * On failure match_count is zero and hits must be ignored. OUTPUT_FULL reports
 * required_capacity only after complete validation. No caller callback fires.
 * monotone describes matched key IDs, not a promise about subsequent inputs;
 * missing_mask is final and is never inferred by trusting sampled key order. */
extern JparserResult jparser_project(const JparserPlan *plan, const void *input, size_t length,
                                     JparserHit *hits, size_t capacity);
extern const char *jparser_status_string(JparserStatus status);
extern const char *jparser_scan_backend(void);

#ifdef __cplusplus
}
#endif
#endif
