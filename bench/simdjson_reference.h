#ifndef CF_JPARSER_SIMDJSON_REFERENCE_H
#define CF_JPARSER_SIMDJSON_REFERENCE_H

#include "jparser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JpBenchSimdjson JpBenchSimdjson;

JpBenchSimdjson *jpbCreateReference(const JparserKey *keys, size_t count);
void jpbDestroyReference(JpBenchSimdjson *reference);
const char *jpbReferenceBackend(void);
void jpbResetReference(JpBenchSimdjson *reference);
/* Sum of document capacities, not allocator RSS or total reserved memory. */
size_t jpbReferenceCapacity(const JpBenchSimdjson *reference);
/* Benchmark-only adapter. Input has at least 64 readable padding bytes. */
JparserResult jpbProjectReference(JpBenchSimdjson *reference, const char *input, size_t length,
                                  size_t available, JparserHit *hits, size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
